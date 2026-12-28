/*
 * HTTP OTA downloader for the crane safety car.
 *
 * The MQTT thread queues a URL and immediately returns to its event loop.
 * This worker resolves the host, performs one plain HTTP GET and streams the
 * body directly into MCUboot slot1. A completed download is only staged; the
 * separate ota_test command arms MCUboot and reset performs the reboot.
 */

#include "ota_http.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include <zephyr/devicetree/partitions.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/dfu/flash_img.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/http/client.h>
#include <zephyr/net/http/parser_url.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/socket.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "car_health.h"
#include "ota_arbiter.h"
#include "ota_manager_service.h"

LOG_MODULE_REGISTER(ota_http, CONFIG_LOG_DEFAULT_LEVEL);

#define OTA_HTTP_DEFAULT_PORT "80"
#define OTA_HTTP_HOST_MAX 128U
#define OTA_HTTP_PATH_MAX 192U
#define OTA_HTTP_PORT_MAX 8U

struct ota_http_download_ctx {
	struct ota_http_result result;
	struct flash_img_context flash;
	size_t expected;
	size_t received;
	bool flash_open;
	bool message_complete;
	bool health_paused;
};

static struct ota_http_download_ctx download_ctx;
static uint8_t http_rx_buffer[CONFIG_APP_OTA_HTTP_RX_BUFFER_SIZE];
static atomic_t download_active = ATOMIC_INIT(0);

K_MSGQ_DEFINE(download_q, sizeof(struct ota_http_download_request), 1, 4);
K_MSGQ_DEFINE(result_q, sizeof(struct ota_http_result), 2, 4);

static struct k_thread ota_http_thread;
K_THREAD_STACK_DEFINE(ota_http_stack, CONFIG_APP_OTA_HTTP_THREAD_STACK_SIZE);

static void fail_download(struct ota_http_download_ctx *ctx, int err,
			  const char *message)
{
	if (ctx->result.err == 0) {
		ctx->result.err = err;
		(void)snprintk(ctx->result.message, sizeof(ctx->result.message),
			       "%s", message);
	}
}

static int parse_http_url(const char *url, char *host, size_t host_len,
			  char *path, size_t path_len, char *port,
			  size_t port_len)
{
	struct http_parser_url parsed;
	uint16_t host_field_len;
	uint16_t host_field_off;
	uint16_t path_field_len;
	uint16_t path_field_off;
	uint16_t query_field_len;
	uint16_t query_field_off;
	uint16_t schema_field_len;
	uint16_t schema_field_off;
	size_t url_len;
	size_t path_pos = 0U;

	if (url == NULL) {
		return -ENOTSUP;
	}

	url_len = strlen(url);
	if (url_len == 0U || url_len > UINT16_MAX) {
		return -ENOMEM;
	}

	http_parser_url_init(&parsed);
	if (http_parser_parse_url(url, url_len, 0, &parsed) != 0) {
		return -EINVAL;
	}

	schema_field_off = parsed.field_data[UF_SCHEMA].off;
	schema_field_len = parsed.field_data[UF_SCHEMA].len;
	host_field_off = parsed.field_data[UF_HOST].off;
	host_field_len = parsed.field_data[UF_HOST].len;
	if ((parsed.field_set & BIT(UF_SCHEMA)) == 0U ||
	    schema_field_len != 4U ||
	    strncasecmp(url + schema_field_off, "http", 4U) != 0) {
		return -ENOTSUP;
	}

	if ((parsed.field_set & BIT(UF_HOST)) == 0U ||
	    host_field_len == 0U || host_field_len >= host_len ||
	    (parsed.field_set & BIT(UF_USERINFO)) != 0U ||
	    (parsed.field_set & BIT(UF_FRAGMENT)) != 0U) {
		return (host_field_len >= host_len) ? -ENOMEM : -EINVAL;
	}

	memcpy(host, url + host_field_off, host_field_len);
	host[host_field_len] = '\0';

	/* The socket and DNS setup currently support IPv4/hostnames only. */
	if (strchr(host, ':') != NULL) {
		return -ENOTSUP;
	}

	if ((parsed.field_set & BIT(UF_PORT)) != 0U) {
		if (parsed.port == 0U ||
		    snprintk(port, port_len, "%u", parsed.port) >= port_len) {
			return -ENOMEM;
		}
	} else if (strlen(OTA_HTTP_DEFAULT_PORT) >= port_len) {
		return -ENOMEM;
	} else {
		(void)strcpy(port, OTA_HTTP_DEFAULT_PORT);
	}

	path_field_off = parsed.field_data[UF_PATH].off;
	path_field_len = parsed.field_data[UF_PATH].len;
	query_field_off = parsed.field_data[UF_QUERY].off;
	query_field_len = parsed.field_data[UF_QUERY].len;
	if ((parsed.field_set & BIT(UF_PATH)) != 0U) {
		if (path_field_len >= path_len) {
			return -ENOMEM;
		}
		memcpy(path, url + path_field_off, path_field_len);
		path_pos = path_field_len;
	} else {
		if (path_len < 2U) {
			return -ENOMEM;
		}
		path[path_pos++] = '/';
	}

	if ((parsed.field_set & BIT(UF_QUERY)) != 0U) {
		if (path_pos + query_field_len + 2U > path_len) {
			return -ENOMEM;
		}
		path[path_pos++] = '?';
		memcpy(path + path_pos, url + query_field_off,
		       query_field_len);
		path_pos += query_field_len;
	}
	path[path_pos] = '\0';

	return 0;
}

static void set_http_status(struct ota_http_download_ctx *ctx,
			    struct http_response *rsp)
{
	if (rsp->http_status_code <= INT32_MAX) {
		ctx->result.http_status = rsp->http_status_code;
	}
}

static int http_response_cb(struct http_response *rsp,
			    enum http_final_call final_data, void *user_data)
{
	struct ota_http_download_ctx *ctx = user_data;
	int ret;

	set_http_status(ctx, rsp);

	if (rsp->http_status_code != 200) {
		fail_download(ctx, -EIO, "HTTP server did not return status 200");
		return -EIO;
	}

	if (rsp->content_length == 0U) {
		fail_download(ctx, -ENOTSUP,
			      "Content-Length is required; chunked responses are unsupported");
		return -ENOTSUP;
	}

	if (!ctx->flash_open) {
		size_t slot_size = PARTITION_SIZE(slot1_partition);

		if (rsp->content_length > slot_size) {
			fail_download(ctx, -EFBIG,
				      "firmware is larger than slot1");
			return -EFBIG;
		}

		ctx->expected = rsp->content_length;
		ret = boot_erase_img_bank(PARTITION_ID(slot1_partition));
		if (ret != 0) {
			fail_download(ctx, ret, "cannot erase slot1");
			return ret;
		}

		ret = flash_img_init_id(&ctx->flash,
					PARTITION_ID(slot1_partition));
		if (ret != 0) {
			fail_download(ctx, ret, "cannot open slot1 for writing");
			return ret;
		}

		ctx->flash_open = true;
		LOG_INF("OTA HTTP: writing %u bytes to slot1",
			(unsigned int)ctx->expected);
	}

	if (rsp->body_frag_len > 0U) {
		if (rsp->body_frag_start == NULL ||
		    ctx->received + rsp->body_frag_len > ctx->expected) {
			fail_download(ctx, -EOVERFLOW,
				      "HTTP body exceeds Content-Length");
			return -EOVERFLOW;
		}

		ret = flash_img_buffered_write(&ctx->flash, rsp->body_frag_start,
					       rsp->body_frag_len, false);
		if (ret != 0) {
			LOG_ERR("OTA HTTP: slot1 write failed at %u: %d",
				(unsigned int)ctx->received, ret);
			fail_download(ctx, ret, "slot1 write failed");
			return ret;
		}

		ctx->received += rsp->body_frag_len;
	}

	if (final_data == HTTP_DATA_FINAL) {
		ctx->message_complete = true;
	}

	return 0;
}

static int resolve_http_host(const char *host, const char *port,
			     struct sockaddr_in *addr)
{
	struct zsock_addrinfo hints = { 0 };
	struct zsock_addrinfo *result = NULL;
	int ret;

	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;

	ret = zsock_getaddrinfo(host, port, &hints, &result);
	if (ret != 0 || result == NULL || result->ai_addr == NULL ||
	    result->ai_addrlen < sizeof(*addr)) {
		if (result != NULL) {
			zsock_freeaddrinfo(result);
		}
		return -EHOSTUNREACH;
	}

	memcpy(addr, result->ai_addr, sizeof(*addr));
	zsock_freeaddrinfo(result);

	return 0;
}

static void finish_download(struct ota_http_download_ctx *ctx)
{
	struct ota_manager_image_info info;
	size_t written;
	int ret;

	if (ctx->result.err != 0) {
		if (ctx->flash_open) {
			(void)flash_img_buffered_write(&ctx->flash, NULL, 0U, true);
			ctx->flash_open = false;
		}
		goto finish;
	}

	if (!ctx->message_complete) {
		fail_download(ctx, -ECONNRESET, "HTTP response ended early");
		goto finish;
	}

	if (ctx->received != ctx->expected) {
		fail_download(ctx, -EIO,
			      "HTTP body length does not match Content-Length");
		goto finish;
	}

	ret = flash_img_buffered_write(&ctx->flash, NULL, 0U, true);
	ctx->flash_open = false;
	if (ret != 0) {
		fail_download(ctx, ret, "slot1 flush failed");
		goto finish;
	}

	written = flash_img_bytes_written(&ctx->flash);
	if (written < ctx->expected) {
		fail_download(ctx, -EIO, "short write to slot1");
		goto finish;
	}

	ret = ota_manager_get_image_info(1U, &info);
	if (ret != 0 || !info.valid) {
		fail_download(ctx, (ret != 0) ? ret : -EINVAL,
			      "slot1 does not contain a valid MCUboot image");
		goto finish;
	}

	ctx->result.body_size = (uint32_t)ctx->expected;
	ctx->result.image_size = info.image_size;
	(void)snprintk(ctx->result.version, sizeof(ctx->result.version), "%s",
		       info.version);
	(void)snprintk(ctx->result.hash, sizeof(ctx->result.hash), "%.8s",
		       info.hash_hex);
	(void)snprintk(ctx->result.message, sizeof(ctx->result.message),
		       "firmware downloaded to slot1");

	LOG_INF("OTA HTTP: slot1 ready, version=%s image=%u body=%u hash=%.16s",
		info.version, info.image_size, (uint32_t)ctx->expected,
		info.hash_hex);

finish:
	ctx->result.body_size = (uint32_t)ctx->received;
	if (ctx->health_paused) {
		car_health_ota_end();
		ctx->health_paused = false;
	}
}

static int download_firmware(const struct ota_http_download_request *request)
{
	char host[OTA_HTTP_HOST_MAX];
	char path[OTA_HTTP_PATH_MAX];
	char port[OTA_HTTP_PORT_MAX];
	struct sockaddr_in addr;
	struct http_request http_req = { 0 };
	static const char *const headers[] = {
		"Accept: application/octet-stream\r\n",
		"Accept-Encoding: identity\r\n",
		"Connection: close\r\n",
		NULL,
	};
	int sock = -1;
	int ret;

	ret = parse_http_url(request->url, host, sizeof(host), path,
			     sizeof(path), port, sizeof(port));
	if (ret != 0) {
		fail_download(&download_ctx, ret, "invalid http URL");
		return ret;
	}

	LOG_INF("OTA HTTP: GET http://%s:%s%s", host, port, path);

	ret = resolve_http_host(host, port, &addr);
	if (ret != 0) {
		fail_download(&download_ctx, ret, "HTTP host lookup failed");
		return ret;
	}

	sock = zsock_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (sock < 0) {
		ret = -errno;
		fail_download(&download_ctx, ret, "cannot create HTTP socket");
		return ret;
	}

	ret = zsock_connect(sock, (struct sockaddr *)&addr, sizeof(addr));
	if (ret != 0) {
		ret = -errno;
		fail_download(&download_ctx, ret, "HTTP connect failed");
		(void)zsock_close(sock);
		return ret;
	}

	http_req.method = HTTP_GET;
	http_req.url = path;
	http_req.host = host;
	http_req.port = (strcmp(port, OTA_HTTP_DEFAULT_PORT) == 0) ? NULL : port;
	http_req.protocol = "HTTP/1.1";
	http_req.response = http_response_cb;
	http_req.recv_buf = http_rx_buffer;
	http_req.recv_buf_len = sizeof(http_rx_buffer);
	http_req.header_fields = headers;

	ret = http_client_req(sock, &http_req, CONFIG_APP_OTA_HTTP_TIMEOUT_MS,
			      &download_ctx);
	(void)zsock_close(sock);

	if (ret < 0 && download_ctx.result.err == 0) {
		fail_download(&download_ctx, ret,
			      (ret == -ETIMEDOUT) ?
				      "HTTP download timed out" :
				      "HTTP request failed");
	}

	return (download_ctx.result.err == 0) ? 0 : download_ctx.result.err;
}

static void ota_http_worker(void *p1, void *p2, void *p3)
{
	struct ota_http_download_request request;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		if (k_msgq_get(&download_q, &request, K_FOREVER) != 0) {
			continue;
		}

		memset(&download_ctx, 0, sizeof(download_ctx));
		car_health_ota_begin();
		download_ctx.health_paused = true;
		(void)snprintk(download_ctx.result.request_id,
			       sizeof(download_ctx.result.request_id), "%s",
			       request.request_id);

		(void)download_firmware(&request);
		finish_download(&download_ctx);

		if (k_msgq_put(&result_q, &download_ctx.result, K_NO_WAIT) != 0) {
			LOG_ERR("OTA HTTP: result queue full, dropping result");
		}

		ota_arbiter_end(request.ota_lock_token);
		atomic_set(&download_active, 0);
	}
}

int ota_http_request_download(const char *url, const char *request_id)
{
	struct ota_http_download_request request = { 0 };
	size_t url_len;

	if (url == NULL || request_id == NULL) {
		return -EINVAL;
	}

	if (!boot_is_img_confirmed()) {
		return -EPERM;
	}

	url_len = strlen(url);
	if (url_len == 0U || url_len >= sizeof(request.url)) {
		return -ENOMEM;
	}

	if (!atomic_cas(&download_active, 0, 1)) {
		return -EBUSY;
	}

	if (ota_arbiter_try_begin(OTA_ARBITER_USER_REMOTE,
					 OTA_ARBITER_STEP_DOWNLOAD,
					 &request.ota_lock_token) != 0) {
		atomic_set(&download_active, 0);
		return -EBUSY;
	}

	(void)snprintk(request.url, sizeof(request.url), "%s", url);
	(void)snprintk(request.request_id, sizeof(request.request_id), "%s",
		       request_id);

	if (k_msgq_put(&download_q, &request, K_NO_WAIT) != 0) {
		ota_arbiter_end(request.ota_lock_token);
		atomic_set(&download_active, 0);
		return -EBUSY;
	}

	return 0;
}

bool ota_http_download_busy(void)
{
	return atomic_get(&download_active) != 0;
}

int ota_http_get_result(struct ota_http_result *result, k_timeout_t timeout)
{
	if (result == NULL) {
		return -EINVAL;
	}

	return k_msgq_get(&result_q, result, timeout);
}

static int ota_http_init(void)
{
	k_thread_create(&ota_http_thread, ota_http_stack,
			K_THREAD_STACK_SIZEOF(ota_http_stack), ota_http_worker,
			NULL, NULL, NULL, CONFIG_APP_OTA_HTTP_THREAD_PRIORITY, 0,
			K_NO_WAIT);
	k_thread_name_set(&ota_http_thread, "ota_http");

	LOG_INF("HTTP OTA worker ready");

	return 0;
}

SYS_INIT(ota_http_init, APPLICATION, 97);
