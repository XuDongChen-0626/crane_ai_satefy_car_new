/*
 * MQTT manager for the crane safety car.
 *
 * Topics and the MQTT client id follow the attached-module protocol, but the
 * car namespace and -car client suffix are used:
 *
 *   OTA subscribe   : ai_safety/<device-tag>/car/ota/server/car
 *   OTA publish     : ai_safety/<device-tag>/car/ota/car/server
 *   Debug subscribe : ai_safety/<device-tag>/car/debug/server/car
 *   Debug publish   : ai_safety/<device-tag>/car/debug/car/server
 *   Client id       : ais<device.no>-car-<short-id>
 *
 * This application owns the car MQTT connection and bridges debug messages
 * to the dedicated Shell backend. It does not include the attached module's
 * industrial-PC power-control or analog-input business.
 */

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/data/json.h>
#include <zephyr/devicetree/partitions.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/mqtt.h>
#include <zephyr/net/socket.h>
#include <zephyr/posix/poll.h>
#include <zephyr/posix/sys/socket.h>
#include <zephyr/random/random.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/util.h>

#include "app_params.h"
#include "car_uplink.h"
#if defined(CONFIG_APP_DEBUG_MQTT)
#include "car_debug_mqtt.h"
#endif
#include "device_identity_service.h"
#include "ota_arbiter.h"
#include "ota_http.h"
#include "ota_manager_service.h"

LOG_MODULE_REGISTER(car_ota_mqtt, CONFIG_LOG_DEFAULT_LEVEL);

#define MQTT_MAX_PAYLOAD 768U
#define MQTT_OTA_CMD_MAX 32U
#define MQTT_OTA_IMAGE_JSON_MAX 224U

enum mqtt_ota_json_field {
	MQTT_OTA_FIELD_CMD,
	MQTT_OTA_FIELD_REQUEST_ID,
	MQTT_OTA_FIELD_URL,
	MQTT_OTA_FIELD_HASH,
};

struct mqtt_ota_command_json {
	char cmd[MQTT_OTA_CMD_MAX];
	char request_id[OTA_HTTP_REQUEST_ID_MAX];
	char url[OTA_HTTP_URL_MAX];
	char hash[OTA_HTTP_HASH_MAX];
};

struct mqtt_ota_simple_response {
	const char *id;
	const char *device;
	const char *host;
	const char *cmd;
	const char *request_id;
	const char *result;
	const char *message;
};

struct mqtt_ota_download_ok_response {
	const char *id;
	const char *device;
	const char *host;
	const char *cmd;
	const char *request_id;
	const char *result;
	const char *message;
	uint8_t slot;
	uint32_t body_size;
	uint32_t image_size;
	const char *version;
	const char *hash;
};

struct mqtt_ota_download_fail_response {
	const char *id;
	const char *device;
	const char *host;
	const char *cmd;
	const char *request_id;
	const char *result;
	const char *message;
	int32_t error;
	int32_t http_status;
	uint32_t body_size;
};

struct mqtt_ota_image_json {
	uint8_t slot;
	const char *version;
	const char *hash;
	uint32_t image_size;
	bool active;
	bool confirmed;
	bool pending;
};

struct mqtt_ota_info_response {
	const char *id;
	const char *device;
	const char *host;
	const char *cmd;
	const char *request_id;
	const char *result;
	const char *message;
	bool confirmed;
	const char *swap_type;
	const char *active;
	const char *slot1;
};

struct mqtt_ota_boot_response {
	const char *id;
	const char *device;
	const char *host;
	const char *cmd;
	const char *result;
	const char *message;
	bool confirmed;
};

struct mqtt_ota_boot_image_response {
	const char *id;
	const char *device;
	const char *host;
	const char *cmd;
	const char *result;
	const char *message;
	bool confirmed;
	uint8_t slot;
	const char *version;
	const char *hash;
	uint32_t image_size;
};

static struct mqtt_client client;
static struct sockaddr_in broker;
static struct pollfd mqtt_fds[1];
static uint8_t rx_buffer[CONFIG_APP_MQTT_RX_BUF_SIZE];
static uint8_t tx_buffer[CONFIG_APP_MQTT_TX_BUF_SIZE];
static bool mqtt_connected;
static bool mqtt_subscribed;
static bool mqtt_subscribe_done;
static int mqtt_subscribe_result;
static uint16_t mqtt_subscribe_message_id;
static bool mqtt_ping_pending;
static int64_t mqtt_ping_deadline_ms;
static volatile bool mqtt_reconfigure_requested;
static char reply_buffer[MQTT_MAX_PAYLOAD];
static struct k_thread mqtt_thread;
static K_KERNEL_STACK_MEMBER(mqtt_stack, CONFIG_APP_MQTT_THREAD_STACK_SIZE);

static struct mqtt_utf8 mqtt_user_name;
static struct mqtt_utf8 mqtt_password;

static char ota_command_topic[CONFIG_APP_MQTT_TOPIC_MAX];
static char ota_reply_topic[CONFIG_APP_MQTT_TOPIC_MAX];
#if defined(CONFIG_APP_DEBUG_MQTT)
static char debug_command_topic[CONFIG_APP_MQTT_TOPIC_MAX];
static char debug_reply_topic[CONFIG_APP_MQTT_TOPIC_MAX];
#endif
static char mqtt_cid[CONFIG_APP_MQTT_CID_MAX];
static bool ota_boot_notice_published;
static uint32_t remote_reset_token;

static void ota_reset_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(ota_reset_work, ota_reset_handler);

static const struct json_obj_descr ota_command_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_command_json, cmd,
			    JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM_NAMED(struct mqtt_ota_command_json, "requestId",
				  request_id, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_command_json, url,
			    JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_command_json, hash,
			    JSON_TOK_STRING_BUF),
};

static const struct json_obj_descr ota_simple_response_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_simple_response, id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_simple_response, device,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_simple_response, host,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_simple_response, cmd,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct mqtt_ota_simple_response, "requestId",
				  request_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_simple_response, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_simple_response, message,
			    JSON_TOK_STRING),
};

static const struct json_obj_descr ota_download_ok_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, id,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, device,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, host,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, cmd,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct mqtt_ota_download_ok_response,
				  "requestId", request_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, message,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, slot,
			    JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, body_size,
			    JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, image_size,
			    JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, version,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_ok_response, hash,
			    JSON_TOK_STRING),
};

static const struct json_obj_descr ota_download_fail_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, id,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, device,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, host,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, cmd,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct mqtt_ota_download_fail_response,
				  "requestId", request_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, message,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, error,
			    JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, http_status,
			    JSON_TOK_INT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_download_fail_response, body_size,
			    JSON_TOK_UINT),
};

static const struct json_obj_descr ota_image_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_image_json, slot, JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_image_json, version,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_image_json, hash, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_image_json, image_size,
			    JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_image_json, active, JSON_TOK_TRUE),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_image_json, confirmed,
			    JSON_TOK_TRUE),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_image_json, pending, JSON_TOK_TRUE),
};

static const struct json_obj_descr ota_info_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, device,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, host,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, cmd, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct mqtt_ota_info_response, "requestId",
				  request_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, message,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, confirmed,
			    JSON_TOK_TRUE),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, swap_type,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, active,
			    JSON_TOK_ENCODED_OBJ),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_info_response, slot1,
			    JSON_TOK_ENCODED_OBJ),
};

static const struct json_obj_descr ota_boot_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_response, id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_response, device,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_response, host,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_response, cmd, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_response, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_response, message,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_response, confirmed,
			    JSON_TOK_TRUE),
};

static const struct json_obj_descr ota_boot_image_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, id,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, device,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, host,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, cmd,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, message,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, confirmed,
			    JSON_TOK_TRUE),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, slot,
			    JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, version,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, hash,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct mqtt_ota_boot_image_response, image_size,
			    JSON_TOK_UINT),
};

static void str_to_lower(char *text)
{
	for (; *text != '\0'; text++) {
		if (*text >= 'A' && *text <= 'Z') {
			*text = (char)(*text - 'A' + 'a');
		}
	}
}

static bool ota_hash_is_valid(const char *hash)
{
	if (strlen(hash) != 8U) {
		return false;
	}

	for (size_t i = 0U; i < 8U; i++) {
		if (!isxdigit((unsigned char)hash[i])) {
			return false;
		}
	}

	return true;
}

static const char *mqtt_client_id(void)
{
	return mqtt_cid;
}

static const char *mqtt_hostname(void)
{
	const char *name = device_identity_get_hostname();

	return (name != NULL && name[0] != '\0') ? name : "ais-car";
}

static int mqtt_build_identity(void)
{
	const char *short_id = device_identity_get_short_id();
	int written;
	int err;

	if (short_id == NULL || short_id[0] == '\0') {
		LOG_ERR("Cannot build MQTT client id without short_id");
		mqtt_cid[0] = '\0';
		return -ENODEV;
	}

	if (CONFIG_APP_MQTT_CID_SUFFIX[0] != '\0') {
		written = snprintk(mqtt_cid, sizeof(mqtt_cid), "%s%s-%s",
				   app_params_device_tag(),
				   CONFIG_APP_MQTT_CID_SUFFIX, short_id);
	} else {
		written = snprintk(mqtt_cid, sizeof(mqtt_cid), "%s-%s",
				   app_params_device_tag(), short_id);
	}
	if (written < 0 || (size_t)written >= sizeof(mqtt_cid)) {
		LOG_ERR("MQTT client id for \"%s-%s\" does not fit in %u bytes",
			app_params_device_tag(), short_id,
			(unsigned int)sizeof(mqtt_cid));
		mqtt_cid[0] = '\0';
		return -ENOMEM;
	}

	err = app_params_format_topic(CONFIG_APP_MQTT_OTA_COMMAND_TOPIC,
				      ota_command_topic,
				      sizeof(ota_command_topic));
	if (err != 0) {
		return err;
	}

	err = app_params_format_topic(CONFIG_APP_MQTT_OTA_REPLY_TOPIC,
				      ota_reply_topic,
				      sizeof(ota_reply_topic));
	if (err != 0) {
		return err;
	}

#if defined(CONFIG_APP_DEBUG_MQTT)
	err = app_params_format_topic(CONFIG_APP_DEBUG_MQTT_COMMAND_TOPIC,
				      debug_command_topic,
				      sizeof(debug_command_topic));
	if (err != 0) {
		return err;
	}
	err = app_params_format_topic(CONFIG_APP_DEBUG_MQTT_REPLY_TOPIC,
				      debug_reply_topic,
				      sizeof(debug_reply_topic));
	if (err != 0) {
		return err;
	}
#endif

	LOG_INF("MQTT OTA identity: client id %s", mqtt_cid);
	LOG_INF("MQTT OTA topics: subscribe=%s reply=%s", ota_command_topic,
		ota_reply_topic);
#if defined(CONFIG_APP_DEBUG_MQTT)
	LOG_INF("MQTT debug topics: subscribe=%s reply=%s",
		debug_command_topic, debug_reply_topic);
#endif

	return 0;
}

static int mqtt_publish_text(const char *topic, const char *text, size_t len,
			     enum mqtt_qos qos)
{
	struct mqtt_publish_param param = { 0 };
	int err;

	if (!mqtt_connected) {
		return -ENOTCONN;
	}

	param.message.topic.qos = qos;
	param.message.topic.topic.utf8 = (uint8_t *)topic;
	param.message.topic.topic.size = strlen(topic);
	param.message.payload.data = (uint8_t *)text;
	param.message.payload.len = len;
	param.message_id = sys_rand16_get();
	param.dup_flag = 0U;
	param.retain_flag = 0U;

	err = mqtt_publish(&client, &param);
	if (err != 0) {
		LOG_WRN_RATELIMIT("MQTT publish to %s failed: %d", topic, err);
	}

	return err;
}

#if defined(CONFIG_APP_DEBUG_MQTT)
static int mqtt_publish_debug_frame(const char *payload, size_t len)
{
	return mqtt_publish_text(debug_reply_topic, payload, len,
				 MQTT_QOS_1_AT_LEAST_ONCE);
}
#endif

static int mqtt_publish_ota_json(const struct json_obj_descr *descr,
				 size_t descr_len, const void *value)
{
	int ret;

	ret = json_obj_encode_buf(descr, descr_len, value, reply_buffer,
				  sizeof(reply_buffer));
	if (ret < 0) {
		LOG_ERR("Cannot encode OTA JSON: %d", ret);
		return ret;
	}

	return mqtt_publish_text(ota_reply_topic, reply_buffer,
				 strlen(reply_buffer),
				 MQTT_QOS_1_AT_LEAST_ONCE);
}

static int mqtt_publish_ota_simple(const char *request_id,
				   const char *command, const char *result,
				   const char *message)
{
	struct mqtt_ota_simple_response response = {
		.id = app_params_device_no(),
		.device = mqtt_client_id(),
		.host = mqtt_hostname(),
		.cmd = command,
		.request_id = request_id,
		.result = result,
		.message = message,
	};

	return mqtt_publish_ota_json(ota_simple_response_descr,
				     ARRAY_SIZE(ota_simple_response_descr),
				     &response);
}

static void mqtt_publish_ota_download_result(
	const struct ota_http_result *result)
{
	int ret;

	if (result->err == 0) {
		struct mqtt_ota_download_ok_response response = {
			.id = app_params_device_no(),
			.device = mqtt_client_id(),
			.host = mqtt_hostname(),
			.cmd = "ota_download",
			.request_id = result->request_id,
			.result = "ok",
			.message = result->message,
			.slot = 1U,
			.body_size = result->body_size,
			.image_size = result->image_size,
			.version = result->version,
			.hash = result->hash,
		};

		ret = mqtt_publish_ota_json(ota_download_ok_descr,
					    ARRAY_SIZE(ota_download_ok_descr),
					    &response);
	} else {
		struct mqtt_ota_download_fail_response response = {
			.id = app_params_device_no(),
			.device = mqtt_client_id(),
			.host = mqtt_hostname(),
			.cmd = "ota_download",
			.request_id = result->request_id,
			.result = "fail",
			.message = result->message,
			.error = result->err,
			.http_status = result->http_status,
			.body_size = result->body_size,
		};

		ret = mqtt_publish_ota_json(ota_download_fail_descr,
					    ARRAY_SIZE(ota_download_fail_descr),
					    &response);
	}

	if (ret != 0) {
		LOG_ERR("Cannot publish OTA download result: %d", ret);
	}
}

static void mqtt_drain_ota_results(void)
{
	struct ota_http_result result;

	while (ota_http_get_result(&result, K_NO_WAIT) == 0) {
		mqtt_publish_ota_download_result(&result);
	}
}

static const char *swap_type_name(void)
{
	switch (mcuboot_swap_type()) {
	case BOOT_SWAP_TYPE_NONE:
		return "none";
	case BOOT_SWAP_TYPE_TEST:
		return "test";
	case BOOT_SWAP_TYPE_PERM:
		return "permanent";
	case BOOT_SWAP_TYPE_REVERT:
		return "revert";
	case BOOT_SWAP_TYPE_FAIL:
		return "fail";
	default:
		return "unknown";
	}
}

static int ota_active_image_info(struct ota_manager_image_info *info)
{
	uint8_t active_area = boot_fetch_active_slot();

	if (active_area == PARTITION_ID(slot0_partition)) {
		return ota_manager_get_image_info(0U, info);
	}
	if (active_area == PARTITION_ID(slot1_partition)) {
		return ota_manager_get_image_info(1U, info);
	}

	return -ENODEV;
}

static int encode_ota_image_json(const struct ota_manager_image_info *info,
				 char *buf, size_t buf_len)
{
	char hash[9];
	struct mqtt_ota_image_json image;
	int ret;

	if (info == NULL || !info->valid) {
		if (buf_len < sizeof("null")) {
			return -ENOMEM;
		}
		(void)strcpy(buf, "null");
		return 0;
	}

	ret = snprintk(hash, sizeof(hash), "%.8s", info->hash_hex);
	if (ret < 0 || (size_t)ret >= sizeof(hash)) {
		return -ENOMEM;
	}

	image = (struct mqtt_ota_image_json) {
		.slot = info->slot,
		.version = info->version,
		.hash = hash,
		.image_size = info->image_size,
		.active = (info->state_flags & OTA_MANAGER_IMAGE_STATE_ACTIVE) != 0,
		.confirmed =
			(info->state_flags & OTA_MANAGER_IMAGE_STATE_CONFIRMED) != 0,
		.pending =
			(info->state_flags & OTA_MANAGER_IMAGE_STATE_PENDING) != 0,
	};

	return json_obj_encode_buf(ota_image_descr, ARRAY_SIZE(ota_image_descr),
				   &image, buf, buf_len);
}

static void mqtt_publish_ota_info(const char *request_id)
{
	struct ota_manager_image_info active;
	struct ota_manager_image_info slot1;
	const struct ota_manager_image_info *active_ptr = NULL;
	const struct ota_manager_image_info *slot1_ptr = NULL;
	struct mqtt_ota_info_response response;
	char active_json[MQTT_OTA_IMAGE_JSON_MAX];
	char slot1_json[MQTT_OTA_IMAGE_JSON_MAX];
	int ret;

	if (ota_active_image_info(&active) == 0) {
		active_ptr = &active;
	}
	if (ota_manager_get_image_info(1U, &slot1) == 0) {
		slot1_ptr = &slot1;
	}

	ret = encode_ota_image_json(active_ptr, active_json,
				    sizeof(active_json));
	if (ret != 0) {
		LOG_ERR("Cannot encode active image JSON: %d", ret);
		return;
	}

	ret = encode_ota_image_json(slot1_ptr, slot1_json, sizeof(slot1_json));
	if (ret != 0) {
		LOG_ERR("Cannot encode slot1 image JSON: %d", ret);
		return;
	}

	response = (struct mqtt_ota_info_response) {
		.id = app_params_device_no(),
		.device = mqtt_client_id(),
		.host = mqtt_hostname(),
		.cmd = "ota_info",
		.request_id = request_id,
		.result = "ok",
		.message = "OTA image information",
		.confirmed = boot_is_img_confirmed(),
		.swap_type = swap_type_name(),
		.active = active_json,
		.slot1 = slot1_json,
	};

	ret = mqtt_publish_ota_json(ota_info_descr, ARRAY_SIZE(ota_info_descr),
				    &response);
	if (ret != 0) {
		LOG_ERR("Cannot publish OTA info: %d", ret);
	}
}

static void mqtt_publish_ota_boot_notice(void)
{
	struct ota_manager_image_info active;
	char hash[9];
	int ret = 0;

	if (ota_boot_notice_published || boot_is_img_confirmed()) {
		return;
	}

	if (ota_active_image_info(&active) != 0) {
		struct mqtt_ota_boot_response response = {
			.id = app_params_device_no(),
			.device = mqtt_client_id(),
			.host = mqtt_hostname(),
			.cmd = "ota_boot",
			.result = "testing",
			.message = "unconfirmed OTA image is running",
			.confirmed = false,
		};

		ret = mqtt_publish_ota_json(ota_boot_descr,
					    ARRAY_SIZE(ota_boot_descr),
					    &response);
	} else {
		struct mqtt_ota_boot_image_response response = {
			.id = app_params_device_no(),
			.device = mqtt_client_id(),
			.host = mqtt_hostname(),
			.cmd = "ota_boot",
			.result = "testing",
			.message = "unconfirmed OTA image is running",
			.confirmed = false,
			.slot = active.slot,
			.version = active.version,
			.hash = hash,
			.image_size = active.image_size,
		};

		ret = snprintk(hash, sizeof(hash), "%.8s", active.hash_hex);
		if (ret < 0 || (size_t)ret >= sizeof(hash)) {
			LOG_ERR("Cannot format OTA boot image hash");
			return;
		}

		ret = mqtt_publish_ota_json(ota_boot_image_descr,
					    ARRAY_SIZE(ota_boot_image_descr),
					    &response);
	}

	if (ret == 0) {
		ota_boot_notice_published = true;
	} else {
		LOG_ERR("Cannot publish OTA boot notice: %d", ret);
	}
}

static void ota_reset_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	uint32_t token = remote_reset_token;

	remote_reset_token = 0U;
	LOG_INF("Executing requested device reset");
	(void)ota_manager_reset();
	ota_arbiter_end(token);
}

static void handle_ota_command(char *payload)
{
	struct mqtt_ota_command_json command = { 0 };
	int64_t fields;
	int ret;

	fields = json_obj_parse(payload, strlen(payload), ota_command_descr,
				ARRAY_SIZE(ota_command_descr), &command);
	if (fields < 0) {
		LOG_WRN("Invalid MQTT OTA JSON: %lld", (long long)fields);
		(void)mqtt_publish_ota_simple("", "unknown", "fail",
					      "invalid JSON");
		return;
	}

	if ((fields & BIT(MQTT_OTA_FIELD_CMD)) == 0U) {
		LOG_WRN("MQTT OTA command is missing");
		(void)mqtt_publish_ota_simple(command.request_id, "unknown",
					      "fail", "missing cmd");
		return;
	}
	str_to_lower(command.cmd);
	LOG_INF("MQTT OTA command: %s", command.cmd);

	if ((fields & BIT(MQTT_OTA_FIELD_REQUEST_ID)) == 0U) {
		(void)mqtt_publish_ota_simple(command.request_id, command.cmd,
					      "fail", "missing requestId");
		return;
	}

	if (strcmp(command.cmd, "ota_download") == 0) {
		if ((fields & BIT(MQTT_OTA_FIELD_URL)) == 0U) {
			(void)mqtt_publish_ota_simple(command.request_id,
						      command.cmd, "fail",
						      "missing or invalid url");
			return;
		}

		ret = ota_http_request_download(command.url,
						command.request_id);
		if (ret == 0) {
			(void)mqtt_publish_ota_simple(command.request_id,
						      command.cmd, "accepted",
						      "download queued");
		} else {
			const char *reason = "download request rejected";

			if (ret == -EBUSY) {
				reason = "another OTA step is in progress";
			} else if (ret == -EPERM) {
				reason = "confirm or roll back the current test image first";
			}

			(void)mqtt_publish_ota_simple(command.request_id,
						      command.cmd, "fail", reason);
		}
		return;
	}

	if (strcmp(command.cmd, "ota_test") == 0) {
		uint32_t token;

		if ((fields & BIT(MQTT_OTA_FIELD_HASH)) == 0U) {
			(void)mqtt_publish_ota_simple(command.request_id,
						      command.cmd, "fail",
						      "missing hash");
			return;
		}
		if (!ota_hash_is_valid(command.hash)) {
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"hash must be exactly 8 hex characters");
			return;
		}

		if (ota_arbiter_try_begin(OTA_ARBITER_USER_REMOTE,
					  OTA_ARBITER_STEP_TEST,
					  &token) != 0) {
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"another OTA step is in progress");
			return;
		}

		ret = ota_manager_request_image_test(command.hash);
		if (ret != 0) {
			const char *reason =
				"hash does not identify a slot1 image";

			if (ret == -EALREADY) {
				reason = "hash matches both slot0 and slot1";
			}

			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail", reason);
			ota_arbiter_end(token);
			return;
		}

		(void)mqtt_publish_ota_simple(
			command.request_id, command.cmd, "ok",
			"MCUboot test image armed; send reset to reboot");
		ota_arbiter_end(token);
		return;
	}

	if (strcmp(command.cmd, "reset") == 0) {
		uint32_t token;

		if (ota_arbiter_try_begin(OTA_ARBITER_USER_REMOTE,
					  OTA_ARBITER_STEP_RESET,
					  &token) != 0) {
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"another OTA step is in progress");
			return;
		}

		ret = mqtt_publish_ota_simple(
			command.request_id, command.cmd, "ok",
			"reset accepted; rebooting in 2 seconds");
		if (ret != 0) {
			ota_arbiter_end(token);
			LOG_ERR("Cannot publish reset acknowledgement: %d", ret);
			return;
		}

		remote_reset_token = token;
		if (k_work_schedule(
			    &ota_reset_work,
			    K_MSEC(CONFIG_APP_MQTT_OTA_RESET_DELAY_MS)) < 0) {
			remote_reset_token = 0U;
			ota_arbiter_end(token);
			LOG_ERR("Cannot schedule device reset");
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"cannot schedule device reset");
			return;
		}
		return;
	}

	if (strcmp(command.cmd, "ota_confirm") == 0) {
		uint32_t token;

		if ((fields & BIT(MQTT_OTA_FIELD_HASH)) != 0U &&
		    !ota_hash_is_valid(command.hash)) {
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"hash must be exactly 8 hex characters");
			return;
		}

		if (ota_arbiter_try_begin(OTA_ARBITER_USER_REMOTE,
					  OTA_ARBITER_STEP_CONFIRM,
					  &token) != 0) {
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"another OTA step is in progress");
			return;
		}

		ret = ota_manager_confirm_image(
			(fields & BIT(MQTT_OTA_FIELD_HASH)) != 0U ?
				command.hash : NULL);
		if (ret == 0) {
			(void)mqtt_publish_ota_simple(command.request_id,
						      command.cmd, "ok",
						      "current image confirmed");
		} else {
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"image confirmation failed");
		}
		ota_arbiter_end(token);
		return;
	}

	if (strcmp(command.cmd, "ota_info") == 0) {
		uint32_t token;

		if (ota_arbiter_try_begin(OTA_ARBITER_USER_REMOTE,
					  OTA_ARBITER_STEP_INFO,
					  &token) != 0) {
			(void)mqtt_publish_ota_simple(
				command.request_id, command.cmd, "fail",
				"another OTA step is in progress");
			return;
		}

		mqtt_publish_ota_info(command.request_id);
		ota_arbiter_end(token);
		return;
	}
	(void)mqtt_publish_ota_simple(command.request_id, command.cmd, "fail",
				      "unsupported OTA command");
}

static void mqtt_event_handler(struct mqtt_client *const c,
			       const struct mqtt_evt *evt)
{
	switch (evt->type) {
	case MQTT_EVT_CONNACK:
		if (evt->result != 0) {
			LOG_ERR("MQTT CONNACK error: %d", evt->result);
			break;
		}

		mqtt_connected = true;
		mqtt_subscribed = false;
		mqtt_subscribe_done = false;
		mqtt_ping_pending = false;
		LOG_INF("MQTT connected to %s:%u (device id \"%s\")",
			app_params_mqtt_server(), app_params_mqtt_port(),
			app_params_device_tag());
		break;

	case MQTT_EVT_DISCONNECT:
		LOG_WRN("MQTT disconnected: %d", evt->result);
		mqtt_connected = false;
		mqtt_subscribed = false;
		mqtt_ping_pending = false;
		if (!mqtt_subscribe_done) {
			mqtt_subscribe_result = -ECONNRESET;
			mqtt_subscribe_done = true;
		}
		break;

	case MQTT_EVT_PUBLISH: {
		const struct mqtt_publish_param *p = &evt->param.publish;
		static char payload[MQTT_MAX_PAYLOAD];
		size_t topic_len = p->message.topic.topic.size;
		uint32_t len = p->message.payload.len;
		bool is_ota_command;
#if defined(CONFIG_APP_DEBUG_MQTT)
		bool is_debug_command = false;
#endif
		int err;

		if (p->message.topic.topic.utf8 == NULL) {
			LOG_WRN_RATELIMIT("Ignoring publish without a topic");
			break;
		}

		is_ota_command =
			topic_len == strlen(ota_command_topic) &&
			memcmp(p->message.topic.topic.utf8, ota_command_topic,
			       topic_len) == 0;
#if defined(CONFIG_APP_DEBUG_MQTT)
		is_debug_command =
			topic_len == strlen(debug_command_topic) &&
			memcmp(p->message.topic.topic.utf8, debug_command_topic,
			       topic_len) == 0;
		if (!is_ota_command && !is_debug_command) {
#else
		if (!is_ota_command) {
#endif
			LOG_WRN_RATELIMIT("Ignoring publish on unexpected topic");
			break;
		}

		if (len == 0U || len >= sizeof(payload)) {
			LOG_WRN("Ignoring MQTT payload of %u bytes", len);
			break;
		}

		err = mqtt_read_publish_payload_blocking(c, payload, len);
		if (err < 0) {
			LOG_ERR("Failed to read MQTT payload: %d", err);
			break;
		}
		payload[len] = '\0';

#if defined(CONFIG_APP_DEBUG_MQTT)
		if (is_debug_command) {
			if (p->retain_flag) {
				LOG_WRN_RATELIMIT("Ignoring retained MQTT debug command");
			} else {
				car_debug_mqtt_handle_payload(payload, len);
			}
			if (p->message.topic.qos ==
			    MQTT_QOS_1_AT_LEAST_ONCE) {
				const struct mqtt_puback_param ack = {
					.message_id = p->message_id,
				};

				err = mqtt_publish_qos1_ack(c, &ack);
				if (err != 0) {
					LOG_WRN("Cannot acknowledge MQTT debug command: %d",
						err);
				}
			}
			break;
		}
#endif
		if (p->message.topic.qos == MQTT_QOS_1_AT_LEAST_ONCE) {
			const struct mqtt_puback_param ack = {
				.message_id = p->message_id,
			};

			err = mqtt_publish_qos1_ack(c, &ack);
			if (err != 0) {
				LOG_WRN("Cannot acknowledge MQTT command: %d",
					err);
			}
		}

		handle_ota_command(payload);
		break;
	}

	case MQTT_EVT_SUBACK:
		if (evt->param.suback.message_id != mqtt_subscribe_message_id) {
			break;
		}

		mqtt_subscribe_result = -EIO;
		if (evt->result == 0 &&
		    evt->param.suback.return_codes.data != NULL &&
		    evt->param.suback.return_codes.len >=
			    (IS_ENABLED(CONFIG_APP_DEBUG_MQTT) ? 2U : 1U)) {
			bool all_accepted = true;

			for (size_t i = 0U;
			     i < evt->param.suback.return_codes.len; i++) {
				if (evt->param.suback.return_codes.data[i] >
				    MQTT_SUBACK_SUCCESS_QoS_2) {
					all_accepted = false;
					break;
				}
			}
			if (all_accepted) {
				mqtt_subscribe_result = 0;
			}
		}
		mqtt_subscribe_done = true;
		if (mqtt_subscribe_result == 0) {
			mqtt_subscribed = true;
			LOG_INF("MQTT subscribed to %s", ota_command_topic);
#if defined(CONFIG_APP_DEBUG_MQTT)
			LOG_INF("MQTT subscribed to %s", debug_command_topic);
#endif
		} else {
			LOG_ERR("MQTT SUBACK rejected: result=%d code=0x%02x",
				evt->result,
				(evt->param.suback.return_codes.len > 0U &&
				 evt->param.suback.return_codes.data != NULL) ?
					evt->param.suback.return_codes.data[0] :
					0U);
		}
		break;

	case MQTT_EVT_PINGRESP:
		mqtt_ping_pending = false;
		break;

	case MQTT_EVT_PUBACK:
	case MQTT_EVT_UNSUBACK:
		break;

	default:
		break;
	}
}

static int mqtt_broker_resolve(void)
{
	struct sockaddr_in *broker4 = &broker;
	int err;

	memset(&broker, 0, sizeof(broker));
	broker4->sin_family = AF_INET;
	broker4->sin_port = htons(app_params_mqtt_port());

	err = zsock_inet_pton(AF_INET, app_params_mqtt_server(),
			      &broker4->sin_addr);
	if (err == 1) {
		return 0;
	}

	{
		struct zsock_addrinfo hints = { 0 };
		struct zsock_addrinfo *res = NULL;

		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;

		err = zsock_getaddrinfo(app_params_mqtt_server(), NULL,
					&hints, &res);
		if (err != 0 || res == NULL) {
			return -EHOSTUNREACH;
		}

		broker4->sin_addr =
			((struct sockaddr_in *)res->ai_addr)->sin_addr;
		zsock_freeaddrinfo(res);
	}

	return 0;
}

static void mqtt_client_configure(void)
{
	mqtt_client_init(&client);

	mqtt_connected = false;
	mqtt_subscribed = false;
	mqtt_subscribe_done = false;
	mqtt_subscribe_result = -EIO;
	mqtt_ping_pending = false;

	client.broker = &broker;
	client.evt_cb = mqtt_event_handler;
	client.client_id.utf8 = (uint8_t *)mqtt_client_id();
	client.client_id.size = strlen(mqtt_client_id());
	client.protocol_version = MQTT_VERSION_3_1_1;
	client.keepalive = CONFIG_MQTT_KEEPALIVE;
	client.clean_session = true;

	if (app_params_mqtt_user()[0] != '\0') {
		mqtt_user_name.utf8 = (const uint8_t *)app_params_mqtt_user();
		mqtt_user_name.size = strlen(app_params_mqtt_user());
		client.user_name = &mqtt_user_name;
	} else {
		client.user_name = NULL;
	}

	if (app_params_mqtt_password()[0] != '\0') {
		mqtt_password.utf8 = (const uint8_t *)app_params_mqtt_password();
		mqtt_password.size = strlen(app_params_mqtt_password());
		client.password = &mqtt_password;
	} else {
		client.password = NULL;
	}

	client.rx_buf = rx_buffer;
	client.rx_buf_size = sizeof(rx_buffer);
	client.tx_buf = tx_buffer;
	client.tx_buf_size = sizeof(tx_buffer);
	client.transport.type = MQTT_TRANSPORT_NON_SECURE;
}

static void mqtt_prepare_fds(void)
{
	mqtt_fds[0].fd = client.transport.tcp.sock;
	mqtt_fds[0].events = POLLIN;
	mqtt_fds[0].revents = 0;
}

static int mqtt_wait_connack(void)
{
	int64_t deadline = k_uptime_get() + CONFIG_APP_MQTT_CONNECT_TIMEOUT_MS;

	while (k_uptime_get() < deadline) {
		int left = (int)(deadline - k_uptime_get());
		int ret;

		if (!car_uplink_is_host_ready()) {
			return -ENETDOWN;
		}

		ret = poll(mqtt_fds, 1, MIN(300, left > 0 ? left : 0));
		if (ret < 0) {
			return -errno;
		}
		if (ret == 0) {
			continue;
		}

		if (mqtt_input(&client) != 0) {
			return -EIO;
		}

		if (mqtt_connected) {
			return 0;
		}
	}

	return -ETIMEDOUT;
}

static int mqtt_subscribe_topics(void)
{
	const uint16_t message_id =
		(uint16_t)(sys_rand16_get() | 1U);
	struct mqtt_topic topics[] = {
		{
			.topic = {
				.utf8 = (uint8_t *)ota_command_topic,
				.size = strlen(ota_command_topic),
			},
			.qos = MQTT_QOS_1_AT_LEAST_ONCE,
		},
#if defined(CONFIG_APP_DEBUG_MQTT)
		{
			.topic = {
				.utf8 = (uint8_t *)debug_command_topic,
				.size = strlen(debug_command_topic),
			},
			.qos = MQTT_QOS_1_AT_LEAST_ONCE,
		},
#endif
	};
	const struct mqtt_subscription_list sub_list = {
		.list = topics,
		.list_count = ARRAY_SIZE(topics),
		.message_id = message_id,
	};

	mqtt_subscribe_done = false;
	mqtt_subscribe_result = -EIO;
	mqtt_subscribe_message_id = message_id;
	mqtt_subscribed = false;

	return mqtt_subscribe(&client, &sub_list);
}

static int mqtt_wait_suback(void)
{
	int64_t deadline = k_uptime_get() + CONFIG_APP_MQTT_CONNECT_TIMEOUT_MS;

	while (k_uptime_get() < deadline) {
		int left = (int)(deadline - k_uptime_get());
		int ret;

		if (!car_uplink_is_host_ready()) {
			return -ENETDOWN;
		}

		ret = poll(mqtt_fds, 1, MIN(300, left > 0 ? left : 0));
		if (ret < 0) {
			return -errno;
		}
		if (ret == 0) {
			continue;
		}

		ret = mqtt_input(&client);
		if (ret != 0) {
			return ret;
		}
		if (mqtt_subscribe_done) {
			return (mqtt_subscribe_result == 0) ?
				0 : -EIO;
		}
	}

	return -ETIMEDOUT;
}

static void mqtt_abort_session(void)
{
	(void)mqtt_abort(&client);
#if defined(CONFIG_APP_DEBUG_MQTT)
	car_debug_mqtt_on_disconnect();
#endif
	mqtt_connected = false;
	mqtt_subscribed = false;
	mqtt_subscribe_done = false;
	mqtt_ping_pending = false;
}

static void mqtt_wait_for_host(void)
{
	bool logged = false;

	while (!car_uplink_is_host_ready()) {
		if (!logged) {
			LOG_WRN("MQTT paused: uplink %s",
				car_uplink_state_name(
					car_uplink_get_state()));
			logged = true;
		}
		(void)app_params_sync_saved();
		k_sleep(K_MSEC(250));
	}

	if (logged) {
		LOG_INF("MQTT uplink ready, resuming connection");
	}
}

static bool mqtt_wait_backoff_ms(const uint32_t delay_ms)
{
	const int64_t deadline_ms = k_uptime_get() + delay_ms;

	while (k_uptime_get() < deadline_ms) {
		int64_t left_ms;
		int sleep_ms;

		if (!car_uplink_is_host_ready()) {
			return false;
		}
		(void)app_params_sync_saved();
		left_ms = deadline_ms - k_uptime_get();
		sleep_ms = (int)MIN((int64_t)250,
				    MAX((int64_t)1, left_ms));
		k_sleep(K_MSEC(sleep_ms));
	}

	return car_uplink_is_host_ready();
}

static uint32_t mqtt_backoff_next(uint32_t delay_ms)
{
	if (delay_ms >= (CONFIG_APP_MQTT_RECONNECT_MAX_DELAY_MS / 2U)) {
		return CONFIG_APP_MQTT_RECONNECT_MAX_DELAY_MS;
	}

	return MIN(delay_ms * 2U,
		   (uint32_t)CONFIG_APP_MQTT_RECONNECT_MAX_DELAY_MS);
}

static void mqtt_ota_thread(void *p1, void *p2, void *p3)
{
	uint32_t reconnect_delay_ms =
		CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		int err;
		int session_err = 0;

		(void)app_params_sync_saved();

		if (!car_uplink_is_host_ready()) {
			reconnect_delay_ms =
				CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;
			mqtt_wait_for_host();
			continue;
		}

		err = mqtt_build_identity();
		if (err != 0) {
			LOG_ERR("Cannot build the MQTT identity: %d", err);
			goto retry_backoff;
		}

		err = mqtt_broker_resolve();
		if (err != 0) {
			LOG_WRN_RATELIMIT("Cannot resolve MQTT broker: %d", err);
			goto retry_backoff;
		}

		mqtt_client_configure();

		err = mqtt_connect(&client);
		if (err != 0) {
			LOG_WRN_RATELIMIT("MQTT connect failed: %d", err);
			goto retry_backoff;
		}

		mqtt_prepare_fds();

		err = mqtt_wait_connack();
		if (err != 0) {
			LOG_WRN_RATELIMIT("MQTT handshake failed: %d", err);
			mqtt_abort_session();
			if (err == -ENETDOWN) {
				reconnect_delay_ms =
					CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;
				continue;
			}
			goto retry_backoff;
		}

		err = mqtt_subscribe_topics();
		if (err != 0) {
			LOG_ERR("MQTT subscribe failed: %d", err);
			mqtt_abort_session();
			goto retry_backoff;
		}

		err = mqtt_wait_suback();
		if (err != 0) {
			LOG_WRN_RATELIMIT("MQTT SUBACK failed: %d", err);
			mqtt_abort_session();
			if (err == -ENETDOWN) {
				reconnect_delay_ms =
					CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;
				continue;
			}
			goto retry_backoff;
		}

		reconnect_delay_ms =
			CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;
		mqtt_publish_ota_boot_notice();
		mqtt_drain_ota_results();

		while (mqtt_connected) {
			int ret;
			int64_t now_ms;
			int64_t keepalive_left;
			int poll_timeout_ms = 500;

			if (!car_uplink_is_host_ready()) {
				session_err = -ENETDOWN;
				break;
			}

			(void)app_params_sync_saved();
			mqtt_drain_ota_results();
#if defined(CONFIG_APP_DEBUG_MQTT)
			car_debug_mqtt_poll();
			if (car_debug_mqtt_is_active()) {
				poll_timeout_ms = 100;
			}
#endif

			if (mqtt_reconfigure_requested) {
				LOG_INF("saved parameters applied, reconnecting "
					"with the new MQTT settings");
				mqtt_reconfigure_requested = false;
				session_err = -ECANCELED;
				break;
			}

			now_ms = k_uptime_get();
			if (mqtt_ping_pending &&
			    now_ms >= mqtt_ping_deadline_ms) {
				LOG_ERR("MQTT PINGRESP timeout after %d ms",
					CONFIG_APP_MQTT_PING_TIMEOUT_MS);
				session_err = -ETIMEDOUT;
				break;
			}

			keepalive_left = mqtt_keepalive_time_left(&client);
			if (!mqtt_ping_pending && keepalive_left <= 0) {
				err = mqtt_ping(&client);
				if (err != 0) {
					session_err = err;
					break;
				}
				mqtt_ping_pending = true;
				mqtt_ping_deadline_ms =
					now_ms + CONFIG_APP_MQTT_PING_TIMEOUT_MS;
				continue;
			}

			if (keepalive_left > 0) {
				poll_timeout_ms =
					MIN(poll_timeout_ms,
					    (int)keepalive_left);
			}
			if (mqtt_ping_pending) {
				int64_t ping_left =
					mqtt_ping_deadline_ms - now_ms;

				poll_timeout_ms =
					MIN(poll_timeout_ms,
					    (int)MAX(1, ping_left));
			}

			ret = poll(mqtt_fds, 1, poll_timeout_ms);
			if (ret < 0) {
				session_err = -errno;
				break;
			}
			if (ret == 0) {
				continue;
			}

			err = mqtt_input(&client);
			if (err != 0) {
				session_err = err;
				break;
			}
		}

		if (session_err == 0) {
			session_err = -ECONNRESET;
		}
		if (session_err == -ENETDOWN) {
			LOG_WRN_RATELIMIT("MQTT session stopped: industrial-PC "
					  "uplink unavailable");
		} else if (session_err != -ECANCELED) {
			LOG_WRN_RATELIMIT("MQTT session ended (%d), "
					  "reconnecting with backoff",
					  session_err);
		}
		mqtt_abort_session();

		if (session_err == -ENETDOWN ||
		    !car_uplink_is_host_ready()) {
			reconnect_delay_ms =
				CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;
			continue;
		}
		if (session_err == -ECANCELED) {
			reconnect_delay_ms =
				CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;
			k_sleep(K_MSEC(500));
			continue;
		}
		goto retry_backoff;

retry_backoff:
		{
			const uint32_t wait_ms = reconnect_delay_ms;

			reconnect_delay_ms =
				mqtt_backoff_next(reconnect_delay_ms);
			if (!mqtt_wait_backoff_ms(wait_ms)) {
				reconnect_delay_ms =
					CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS;
			}
		}
	}
}

static void mqtt_params_changed(void *user_data)
{
	ARG_UNUSED(user_data);

	if (mqtt_connected) {
		mqtt_reconfigure_requested = true;
	}
}

static int car_ota_mqtt_init(void)
{
	if (mqtt_build_identity() != 0) {
		LOG_ERR("MQTT OTA identity is invalid; check device.no and the "
			"OTA topic templates");
	}

#if defined(CONFIG_APP_DEBUG_MQTT)
	if (car_debug_mqtt_bind(mqtt_publish_debug_frame) != 0) {
		LOG_ERR("Cannot bind MQTT debug output publisher");
	}
#endif

	(void)app_params_register_change_cb(mqtt_params_changed, NULL);

	k_thread_create(&mqtt_thread, mqtt_stack,
			K_KERNEL_STACK_SIZEOF(mqtt_stack), mqtt_ota_thread,
			NULL, NULL, NULL, CONFIG_APP_MQTT_THREAD_PRIORITY, 0,
			K_NO_WAIT);
	k_thread_name_set(&mqtt_thread, "car_ota_mqtt");

	LOG_INF("Car MQTT OTA manager ready (client id %s)", mqtt_client_id());

	return 0;
}

SYS_INIT(car_ota_mqtt_init, APPLICATION, 96);
