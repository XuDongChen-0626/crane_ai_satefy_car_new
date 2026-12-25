/*
 * Session-gated MQTT Shell transport for the car.
 *
 * The dedicated Zephyr Shell backend is quiet while no debug session exists:
 * input reads return no data and all Shell output is discarded. A successful
 * session login enables continuous byte-stream transport, so asynchronous
 * commands such as "net ping" keep producing output until they finish.
 */

#include "car_debug_mqtt.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/data/json.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_log_backend.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "app_params.h"

LOG_MODULE_REGISTER(car_debug_mqtt, CONFIG_LOG_DEFAULT_LEVEL);

#define DEBUG_TYPE_MAX 16U
#define DEBUG_EVENT_MAX 16U
#define DEBUG_REQ_ID_MAX 65U
#define DEBUG_USERNAME_MAX 72U
#define DEBUG_PASSWORD_MAX 48U
#define DEBUG_SESSION_ID_LEN 32U
#define DEBUG_SESSION_ID_MAX (DEBUG_SESSION_ID_LEN + 1U)
#define DEBUG_COMMAND_JSON_MAX ((CONFIG_SHELL_CMD_BUFF_SIZE * 2U) + 1U)
#define DEBUG_CONTROL_MAX 16U
#define DEBUG_WIRE_BUF_SIZE 768U
#define DEBUG_OUTPUT_BURST 4U
#define DEBUG_REQ_HISTORY 8U
#define DEBUG_SESSION_RANDOM_BYTES 16U
#define DEBUG_CLOSE_QUIET_MS 50

enum debug_json_field {
	DEBUG_FIELD_TYPE,
	DEBUG_FIELD_EVENT,
	DEBUG_FIELD_REQ_ID,
	DEBUG_FIELD_USERNAME,
	DEBUG_FIELD_PASSWORD,
	DEBUG_FIELD_SESSION_ID,
	DEBUG_FIELD_TTL_SECONDS,
	DEBUG_FIELD_CMD,
	DEBUG_FIELD_CONTROL,
};

enum debug_lifecycle {
	DEBUG_LIFECYCLE_DISABLED = 0,
	DEBUG_LIFECYCLE_ACTIVE,
	DEBUG_LIFECYCLE_STOPPING,
};

struct debug_input_json {
	char type[DEBUG_TYPE_MAX];
	char event[DEBUG_EVENT_MAX];
	char req_id[DEBUG_REQ_ID_MAX];
	char username[DEBUG_USERNAME_MAX];
	char password[DEBUG_PASSWORD_MAX];
	char session_id[DEBUG_SESSION_ID_MAX];
	uint32_t ttl_seconds;
	char cmd[DEBUG_COMMAND_JSON_MAX];
	char control[DEBUG_CONTROL_MAX];
};

struct debug_session_status_json {
	const char *type;
	const char *event;
	const char *req_id;
	const char *session_id;
	const char *result;
	const char *error;
	const char *message;
};

struct debug_login_ok_json {
	const char *type;
	const char *event;
	const char *req_id;
	const char *result;
	const char *session_id;
	uint32_t ttl_seconds;
};

struct debug_ack_json {
	const char *type;
	const char *req_id;
	const char *session_id;
	const char *result;
	const char *error;
	const char *message;
};

struct debug_chunk_json {
	const char *type;
	const char *session_id;
	uint32_t chunk;
	const char *data;
};

static const struct json_obj_descr debug_input_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct debug_input_json, type,
			    JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct debug_input_json, event,
			    JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_input_json, "reqId",
				  req_id, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct debug_input_json, username,
			    JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct debug_input_json, password,
			    JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_input_json, "sessionId",
				  session_id, JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_input_json, "ttlSeconds",
				  ttl_seconds, JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct debug_input_json, cmd,
			    JSON_TOK_STRING_BUF),
	JSON_OBJ_DESCR_PRIM(struct debug_input_json, control,
			    JSON_TOK_STRING_BUF),
};

static const struct json_obj_descr debug_session_status_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct debug_session_status_json, type,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_session_status_json, event,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_session_status_json, "reqId",
				  req_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_session_status_json,
				  "sessionId", session_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_session_status_json, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_session_status_json, error,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_session_status_json, message,
			    JSON_TOK_STRING),
};

static const struct json_obj_descr debug_login_ok_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct debug_login_ok_json, type,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_login_ok_json, event,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_login_ok_json, "reqId",
				  req_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_login_ok_json, result,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_login_ok_json, "sessionId",
				  session_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_login_ok_json, "ttlSeconds",
				  ttl_seconds, JSON_TOK_UINT),
};

static const struct json_obj_descr debug_ack_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct debug_ack_json, type, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_ack_json, "reqId",
				  req_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_ack_json, "sessionId",
				  session_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_ack_json, result, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_ack_json, error, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_ack_json, message, JSON_TOK_STRING),
};

static const struct json_obj_descr debug_chunk_descr[] = {
	JSON_OBJ_DESCR_PRIM(struct debug_chunk_json, type,
			    JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM_NAMED(struct debug_chunk_json, "sessionId",
				  session_id, JSON_TOK_STRING),
	JSON_OBJ_DESCR_PRIM(struct debug_chunk_json, chunk, JSON_TOK_UINT),
	JSON_OBJ_DESCR_PRIM(struct debug_chunk_json, data,
			    JSON_TOK_STRING),
};

struct debug_fifo {
	uint8_t *buffer;
	size_t size;
	size_t head;
	size_t tail;
	size_t count;
};

static uint8_t debug_rx_storage[CONFIG_APP_DEBUG_MQTT_RX_BUFFER_SIZE];
static uint8_t debug_tx_storage[CONFIG_APP_DEBUG_MQTT_TX_BUFFER_SIZE];
static struct debug_fifo debug_rx_fifo = {
	.buffer = debug_rx_storage,
	.size = sizeof(debug_rx_storage),
};
static struct debug_fifo debug_tx_fifo = {
	.buffer = debug_tx_storage,
	.size = sizeof(debug_tx_storage),
};
static struct k_spinlock debug_fifo_lock;

struct debug_shell_context {
	shell_transport_handler_t handler;
	void *context;
	bool initialized;
};

static struct debug_shell_context debug_shell_ctx;

struct debug_session {
	bool active;
	char id[DEBUG_SESSION_ID_MAX];
	int64_t expires_at_ms;
	char login_req_id[DEBUG_REQ_ID_MAX];
	uint32_t output_chunk_seq;
	char recent_req_ids[DEBUG_REQ_HISTORY][DEBUG_REQ_ID_MAX];
	uint8_t recent_req_next;
};

static struct debug_session debug_session;
static atomic_t debug_session_active = ATOMIC_INIT(0);
static atomic_t debug_transport_enabled = ATOMIC_INIT(0);
static atomic_t debug_cleanup_input = ATOMIC_INIT(0);
static enum debug_lifecycle debug_lifecycle = DEBUG_LIFECYCLE_DISABLED;
static int64_t debug_close_quiet_since_ms;
static bool debug_pending_login;
static char debug_pending_login_req_id[DEBUG_REQ_ID_MAX];
static uint32_t debug_pending_login_ttl_s;
static uint8_t debug_failed_logins;
static int64_t debug_locked_until_ms;
static car_debug_mqtt_publish_t debug_publish_cb;
static struct debug_input_json debug_input;
static char debug_wire_buffer[DEBUG_WIRE_BUF_SIZE];

static void debug_fifo_clear(struct debug_fifo *fifo)
{
	k_spinlock_key_t key = k_spin_lock(&debug_fifo_lock);

	fifo->head = 0U;
	fifo->tail = 0U;
	fifo->count = 0U;
	k_spin_unlock(&debug_fifo_lock, key);
}

static size_t debug_fifo_count(struct debug_fifo *fifo)
{
	size_t count;

	k_spinlock_key_t key = k_spin_lock(&debug_fifo_lock);
	count = fifo->count;
	k_spin_unlock(&debug_fifo_lock, key);
	return count;
}

static bool debug_fifo_try_write(struct debug_fifo *fifo,
				 const uint8_t *data, size_t len)
{
	bool ok;

	if (len == 0U || len > fifo->size) {
		return false;
	}

	k_spinlock_key_t key = k_spin_lock(&debug_fifo_lock);

	if (fifo->size - fifo->count < len) {
		k_spin_unlock(&debug_fifo_lock, key);
		return false;
	}

	for (size_t i = 0U; i < len; i++) {
		fifo->buffer[fifo->tail] = data[i];
		fifo->tail = (fifo->tail + 1U) % fifo->size;
	}
	fifo->count += len;
	ok = true;

	k_spin_unlock(&debug_fifo_lock, key);
	return ok;
}

static size_t debug_fifo_write_partial(struct debug_fifo *fifo,
				       const uint8_t *data, size_t len)
{
	size_t written = 0U;

	k_spinlock_key_t key = k_spin_lock(&debug_fifo_lock);
	size_t free_bytes = fifo->size - fifo->count;
	size_t amount = MIN(len, free_bytes);

	for (size_t i = 0U; i < amount; i++) {
		fifo->buffer[fifo->tail] = data[i];
		fifo->tail = (fifo->tail + 1U) % fifo->size;
	}
	fifo->count += amount;
	written = amount;
	k_spin_unlock(&debug_fifo_lock, key);

	return written;
}

static size_t debug_fifo_read(struct debug_fifo *fifo, uint8_t *data,
			      size_t len)
{
	size_t amount;

	k_spinlock_key_t key = k_spin_lock(&debug_fifo_lock);
	amount = MIN(len, fifo->count);
	for (size_t i = 0U; i < amount; i++) {
		data[i] = fifo->buffer[fifo->head];
		fifo->head = (fifo->head + 1U) % fifo->size;
	}
	fifo->count -= amount;
	k_spin_unlock(&debug_fifo_lock, key);

	return amount;
}

static size_t debug_fifo_peek(struct debug_fifo *fifo, uint8_t *data,
			      size_t len)
{
	size_t amount;
	size_t pos;

	k_spinlock_key_t key = k_spin_lock(&debug_fifo_lock);
	amount = MIN(len, fifo->count);
	pos = fifo->head;
	for (size_t i = 0U; i < amount; i++) {
		data[i] = fifo->buffer[pos];
		pos = (pos + 1U) % fifo->size;
	}
	k_spin_unlock(&debug_fifo_lock, key);

	return amount;
}

static void debug_fifo_discard(struct debug_fifo *fifo, size_t len)
{
	k_spinlock_key_t key = k_spin_lock(&debug_fifo_lock);
	size_t amount = MIN(len, fifo->count);

	fifo->head = (fifo->head + amount) % fifo->size;
	fifo->count -= amount;
	k_spin_unlock(&debug_fifo_lock, key);
}

static void debug_signal_rx_ready(void)
{
	if (debug_shell_ctx.handler != NULL) {
		debug_shell_ctx.handler(SHELL_TRANSPORT_EVT_RX_RDY,
					debug_shell_ctx.context);
	}
}

static void debug_signal_tx_ready(void)
{
	if (debug_shell_ctx.handler != NULL) {
		debug_shell_ctx.handler(SHELL_TRANSPORT_EVT_TX_RDY,
					debug_shell_ctx.context);
	}
}

static void debug_queue_bytes(const uint8_t *data, size_t len)
{
	if (debug_fifo_try_write(&debug_rx_fifo, data, len)) {
		debug_signal_rx_ready();
	}
}

static int debug_shell_init(const struct shell_transport *transport,
			    const void *config,
			    shell_transport_handler_t evt_handler,
			    void *context)
{
	ARG_UNUSED(transport);
	ARG_UNUSED(config);

	debug_fifo_clear(&debug_rx_fifo);
	debug_fifo_clear(&debug_tx_fifo);
	debug_shell_ctx.handler = evt_handler;
	debug_shell_ctx.context = context;
	debug_shell_ctx.initialized = true;

	return 0;
}

static int debug_shell_uninit(const struct shell_transport *transport)
{
	ARG_UNUSED(transport);
	debug_shell_ctx.initialized = false;
	return 0;
}

static int debug_shell_enable(const struct shell_transport *transport,
			      bool blocking_tx)
{
	ARG_UNUSED(transport);
	ARG_UNUSED(blocking_tx);
	return debug_shell_ctx.initialized ? 0 : -ENODEV;
}

static int debug_shell_write(const struct shell_transport *transport,
			     const void *data, size_t length, size_t *cnt)
{
	ARG_UNUSED(transport);

	if (!debug_shell_ctx.initialized) {
		*cnt = 0U;
		return -ENODEV;
	}

	if (atomic_get(&debug_transport_enabled) == 0) {
		*cnt = length;
		return 0;
	}

	*cnt = debug_fifo_write_partial(&debug_tx_fifo, data, length);
	return 0;
}

static int debug_shell_read(const struct shell_transport *transport,
			    void *data, size_t length, size_t *cnt)
{
	ARG_UNUSED(transport);

	if (!debug_shell_ctx.initialized) {
		*cnt = 0U;
		return -ENODEV;
	}

	if (atomic_get(&debug_transport_enabled) == 0 &&
	    atomic_get(&debug_cleanup_input) == 0) {
		*cnt = 0U;
		return 0;
	}

	*cnt = debug_fifo_read(&debug_rx_fifo, data, length);
	return 0;
}

static const struct shell_transport_api debug_shell_transport_api = {
	.init = debug_shell_init,
	.uninit = debug_shell_uninit,
	.enable = debug_shell_enable,
	.write = debug_shell_write,
	.read = debug_shell_read,
};

static const struct shell_transport debug_shell_transport = {
	.api = &debug_shell_transport_api,
	.ctx = &debug_shell_ctx,
};

SHELL_DEFINE(shell_debug, CONFIG_APP_DEBUG_MQTT_PROMPT, &debug_shell_transport,
	     CONFIG_APP_DEBUG_MQTT_LOG_QUEUE_SIZE, 0,
	     SHELL_FLAG_OLF_CRLF);

static int debug_publish_json(const struct json_obj_descr *descr,
			      size_t descr_len, const void *value)
{
	int ret;

	if (debug_publish_cb == NULL) {
		return -ENOTCONN;
	}

	ret = json_obj_encode_buf(descr, descr_len, value, debug_wire_buffer,
				  sizeof(debug_wire_buffer));
	if (ret != 0) {
		return ret;
	}

	return debug_publish_cb(debug_wire_buffer, strlen(debug_wire_buffer));
}

static int debug_send_session_status(const char *event, const char *req_id,
				     const char *session_id, const char *result,
				     const char *error, const char *message)
{
	const struct debug_session_status_json response = {
		.type = "session",
		.event = event,
		.req_id = req_id,
		.session_id = session_id,
		.result = result,
		.error = error,
		.message = message,
	};

	return debug_publish_json(debug_session_status_descr,
				  ARRAY_SIZE(debug_session_status_descr),
				  &response);
}

static int debug_send_login_ok(const char *req_id, const char *session_id,
			       uint32_t ttl_seconds)
{
	const struct debug_login_ok_json response = {
		.type = "session",
		.event = "login",
		.req_id = req_id,
		.result = "ok",
		.session_id = session_id,
		.ttl_seconds = ttl_seconds,
	};

	return debug_publish_json(debug_login_ok_descr,
				  ARRAY_SIZE(debug_login_ok_descr), &response);
}

static int debug_send_ack(const char *req_id, const char *session_id,
			  const char *result, const char *error,
			  const char *message)
{
	const struct debug_ack_json response = {
		.type = "debug",
		.req_id = req_id,
		.session_id = session_id,
		.result = result,
		.error = error,
		.message = message,
	};

	return debug_publish_json(debug_ack_descr,
				  ARRAY_SIZE(debug_ack_descr), &response);
}

static int debug_send_chunk(const char *session_id, uint32_t chunk_no,
			    const char *data)
{
	const struct debug_chunk_json response = {
		.type = "debug",
		.session_id = session_id,
		.chunk = chunk_no,
		.data = data,
	};

	return debug_publish_json(debug_chunk_descr,
				  ARRAY_SIZE(debug_chunk_descr), &response);
}

static void debug_publish_or_log(const char *what, int ret)
{
	if (ret != 0) {
		LOG_WRN_RATELIMIT("Cannot publish MQTT debug %s: %d", what,
				  ret);
	}
}

static bool debug_secret_equal(const char *left, const char *right)
{
	size_t left_len = strlen(left);
	size_t right_len = strlen(right);
	size_t max_len = MAX(left_len, right_len);
	uint32_t diff = (uint32_t)left_len ^ (uint32_t)right_len;

	for (size_t i = 0U; i < max_len; i++) {
		uint8_t a = (i < left_len) ? (uint8_t)left[i] : 0U;
		uint8_t b = (i < right_len) ? (uint8_t)right[i] : 0U;

		diff |= (uint32_t)(a ^ b);
	}

	return diff == 0U;
}

static bool debug_session_id_equal(const char *candidate)
{
	size_t expected_len = strlen(debug_session.id);
	size_t candidate_len = strlen(candidate);
	uint32_t diff = (uint32_t)expected_len ^ (uint32_t)candidate_len;
	size_t max_len = MAX(expected_len, candidate_len);

	for (size_t i = 0U; i < max_len; i++) {
		uint8_t a = (i < expected_len) ?
				    (uint8_t)debug_session.id[i] : 0U;
		uint8_t b = (i < candidate_len) ?
				    (uint8_t)candidate[i] : 0U;

		diff |= (uint32_t)(a ^ b);
	}

	return diff == 0U;
}

static int debug_build_username(char *buf, size_t len)
{
	int written = snprintk(buf, len, "%s%s",
			       CONFIG_APP_DEBUG_MQTT_USERNAME_PREFIX,
			       app_params_device_tag());

	if (written < 0 || (size_t)written >= len) {
		return -ENOMEM;
	}

	return 0;
}

static int debug_generate_session_id(char *buf, size_t len)
{
	static const char hex[] = "0123456789abcdef";
	uint8_t random[DEBUG_SESSION_RANDOM_BYTES];
	int ret;

	if (len < DEBUG_SESSION_ID_MAX) {
		return -ENOMEM;
	}

	ret = sys_csrand_get(random, sizeof(random));
	if (ret != 0) {
		return ret;
	}

	for (size_t i = 0U; i < ARRAY_SIZE(random); i++) {
		buf[i * 2U] = hex[random[i] >> 4];
		buf[i * 2U + 1U] = hex[random[i] & 0x0fU];
	}
	buf[DEBUG_SESSION_ID_LEN] = '\0';

	return 0;
}

static uint32_t debug_clamp_ttl(uint32_t requested)
{
	uint32_t ttl = (requested != 0U) ? requested :
		       (uint32_t)CONFIG_APP_DEBUG_MQTT_SESSION_DEFAULT_TTL_S;

	if (ttl < CONFIG_APP_DEBUG_MQTT_SESSION_MIN_TTL_S) {
		return CONFIG_APP_DEBUG_MQTT_SESSION_MIN_TTL_S;
	}
	if (ttl > CONFIG_APP_DEBUG_MQTT_SESSION_MAX_TTL_S) {
		return CONFIG_APP_DEBUG_MQTT_SESSION_MAX_TTL_S;
	}
	return ttl;
}

static uint32_t debug_remaining_ttl_s(int64_t now_ms)
{
	int64_t remaining_ms = debug_session.expires_at_ms - now_ms;

	if (remaining_ms <= 0) {
		return 0U;
	}
	return (uint32_t)((remaining_ms + 999) / 1000);
}

static bool debug_req_seen(const char *req_id)
{
	for (size_t i = 0U; i < DEBUG_REQ_HISTORY; i++) {
		if (debug_session.recent_req_ids[i][0] != '\0' &&
		    strcmp(debug_session.recent_req_ids[i], req_id) == 0) {
			return true;
		}
	}
	return false;
}

static void debug_remember_req(const char *req_id)
{
	(void)snprintk(
		debug_session.recent_req_ids[debug_session.recent_req_next],
		DEBUG_REQ_ID_MAX, "%s", req_id);
	debug_session.recent_req_next =
		(uint8_t)((debug_session.recent_req_next + 1U) %
			  DEBUG_REQ_HISTORY);
}

static bool debug_shell_is_idle(void)
{
	volatile struct shell_ctx *ctx =
		(volatile struct shell_ctx *)shell_debug.ctx;

	return ctx != NULL && ctx->bypass == NULL &&
	       ctx->ctx.flags.cmd_ctx == 0U &&
	       ctx->ctx.flags.processing == 0U;
}

static void debug_clear_session_state(void)
{
	atomic_set(&debug_transport_enabled, 0);
	atomic_set(&debug_session_active, 0);
	atomic_set(&debug_cleanup_input, 0);
	memset(&debug_session, 0, sizeof(debug_session));
	debug_fifo_clear(&debug_rx_fifo);
	debug_fifo_clear(&debug_tx_fifo);
}

static void debug_shell_log_backend_prepare(void)
{
#if defined(CONFIG_SHELL_LOG_BACKEND)
	const struct shell_log_backend *backend = shell_debug.log_backend;

	if (backend == NULL) {
		return;
	}

	/* Initialize and attach once at boot so later session activation does
	 * not reapply CONFIG_LOG_DEFAULT_LEVEL over per-module runtime filters.
	 */
	z_shell_log_backend_enable(backend, (void *)&shell_debug,
				   CONFIG_LOG_DEFAULT_LEVEL);
	log_backend_deactivate(backend->backend);
	backend->control_block->state = SHELL_LOG_BACKEND_DISABLED;
#endif
}

static void debug_shell_log_backend_set(bool enable)
{
#if defined(CONFIG_SHELL_LOG_BACKEND)
	const struct shell_log_backend *backend = shell_debug.log_backend;

	if (backend == NULL) {
		return;
	}

	if (enable) {
		if (log_backend_is_active(backend->backend) &&
		    backend->control_block->state == SHELL_LOG_BACKEND_ENABLED) {
			return;
		}
		mpsc_pbuf_init(backend->mpsc_buffer,
			       backend->mpsc_buffer_config);
		log_output_ctx_set(backend->log_output, (void *)&shell_debug);
		atomic_set(&backend->control_block->dropped_cnt, 0);
		backend->control_block->state = SHELL_LOG_BACKEND_ENABLED;
		log_backend_activate(backend->backend, (void *)&shell_debug);
	} else {
		log_backend_deactivate(backend->backend);
		backend->control_block->state = SHELL_LOG_BACKEND_DISABLED;
	}
#else
	ARG_UNUSED(enable);
#endif
}

static void debug_start_session(const char *req_id, uint32_t ttl,
				int64_t now_ms)
{
	char session_id[DEBUG_SESSION_ID_MAX];
	int ret;

	ret = debug_generate_session_id(session_id, sizeof(session_id));
	if (ret != 0) {
		debug_publish_or_log("login entropy",
			debug_send_session_status("login", req_id, "", "fail",
						  "session_error",
						  "cannot generate session id"));
		return;
	}

	debug_clear_session_state();
	debug_session.active = true;
	(void)snprintk(debug_session.id, sizeof(debug_session.id), "%s",
		       session_id);
	(void)snprintk(debug_session.login_req_id,
		       sizeof(debug_session.login_req_id), "%s", req_id);
	debug_session.expires_at_ms = now_ms + (int64_t)ttl * 1000;
	debug_session.output_chunk_seq = 0U;
	atomic_set(&debug_session_active, 1);

	ret = debug_send_login_ok(req_id, debug_session.id, ttl);
	if (ret != 0) {
		debug_publish_or_log("login response", ret);
		debug_clear_session_state();
		debug_lifecycle = DEBUG_LIFECYCLE_DISABLED;
		return;
	}

	debug_lifecycle = DEBUG_LIFECYCLE_ACTIVE;
	atomic_set(&debug_transport_enabled, 1);
	debug_shell_log_backend_set(true);
	if (CONFIG_APP_DEBUG_MQTT_PROMPT[0] != '\0') {
		debug_queue_bytes((const uint8_t *)"\r\n", 2U);
	}
	LOG_INF("MQTT debug session opened (ttl=%u s)", ttl);
}

static void debug_begin_close(bool cancel_shell)
{
	if (debug_lifecycle == DEBUG_LIFECYCLE_DISABLED) {
		return;
	}

	atomic_set(&debug_transport_enabled, 0);
	debug_shell_log_backend_set(false);
	atomic_set(&debug_session_active, 0);
	debug_fifo_clear(&debug_tx_fifo);
	debug_fifo_clear(&debug_rx_fifo);
	debug_signal_tx_ready();
	memset(&debug_session, 0, sizeof(debug_session));
	debug_close_quiet_since_ms = 0;
	debug_lifecycle = DEBUG_LIFECYCLE_STOPPING;

	if (cancel_shell) {
		static const uint8_t ctrl_c = 0x03U;

		atomic_set(&debug_cleanup_input, 1);
		(void)debug_fifo_try_write(&debug_rx_fifo, &ctrl_c, 1U);
		debug_signal_rx_ready();
	} else {
		atomic_set(&debug_cleanup_input, 0);
	}
}

static void debug_finish_close_if_ready(int64_t now_ms)
{
	char pending_req[DEBUG_REQ_ID_MAX];
	uint32_t pending_ttl;

	if (debug_lifecycle != DEBUG_LIFECYCLE_STOPPING) {
		return;
	}

	if (!debug_shell_is_idle() || debug_fifo_count(&debug_rx_fifo) != 0U) {
		debug_close_quiet_since_ms = 0;
		return;
	}

	if (debug_close_quiet_since_ms == 0) {
		debug_close_quiet_since_ms = now_ms;
		return;
	}
	if (now_ms - debug_close_quiet_since_ms < DEBUG_CLOSE_QUIET_MS) {
		return;
	}

	debug_fifo_clear(&debug_rx_fifo);
	debug_fifo_clear(&debug_tx_fifo);
	atomic_set(&debug_cleanup_input, 0);
	debug_close_quiet_since_ms = 0;
	debug_lifecycle = DEBUG_LIFECYCLE_DISABLED;

	if (debug_pending_login) {
		(void)snprintk(pending_req, sizeof(pending_req), "%s",
			       debug_pending_login_req_id);
		pending_ttl = debug_pending_login_ttl_s;
		debug_pending_login = false;
		debug_pending_login_req_id[0] = '\0';
		debug_start_session(pending_req, pending_ttl, now_ms);
	}
}
static void debug_expire_if_needed(int64_t now_ms)
{
	char expired_id[DEBUG_SESSION_ID_MAX];
	int ret;

	if (debug_lifecycle != DEBUG_LIFECYCLE_ACTIVE ||
	    !debug_session.active || now_ms < debug_session.expires_at_ms) {
		return;
	}

	(void)snprintk(expired_id, sizeof(expired_id), "%s",
		       debug_session.id);
	debug_begin_close(true);
	LOG_INF("MQTT debug session expired");

	ret = debug_send_session_status("expired", "", expired_id,
					"expired", "session_expired",
					"debug session expired");
	debug_publish_or_log("session expiry", ret);
}

static void debug_handle_login(int64_t fields, int64_t now_ms)
{
	char expected_username[DEBUG_USERNAME_MAX];
	uint32_t ttl;
	int ret;

	if ((fields & BIT(DEBUG_FIELD_REQ_ID)) == 0U ||
	    debug_input.req_id[0] == '\0') {
		debug_publish_or_log("login error",
			debug_send_session_status("login", debug_input.req_id, "",
						  "fail", "missing_req_id",
						  "missing reqId"));
		return;
	}

	if (debug_locked_until_ms > now_ms) {
		debug_publish_or_log("login lockout",
			debug_send_session_status("login", debug_input.req_id, "",
						  "fail", "login_locked",
						  "too many failed logins; retry later"));
		return;
	}
	if (debug_locked_until_ms != 0 && debug_locked_until_ms <= now_ms) {
		debug_locked_until_ms = 0;
		debug_failed_logins = 0U;
	}

	if ((fields & (BIT(DEBUG_FIELD_USERNAME) |
		      BIT(DEBUG_FIELD_PASSWORD))) !=
	    (BIT(DEBUG_FIELD_USERNAME) | BIT(DEBUG_FIELD_PASSWORD))) {
		debug_publish_or_log("login error",
			debug_send_session_status("login", debug_input.req_id, "",
						  "fail", "missing_credentials",
						  "missing username or password"));
		return;
	}

	ret = debug_build_username(expected_username,
				   sizeof(expected_username));
	if (ret != 0 ||
	    strcmp(debug_input.username, expected_username) != 0 ||
	    !debug_secret_equal(debug_input.password,
				CONFIG_APP_DEBUG_MQTT_PASSWORD)) {
		debug_failed_logins++;
		if (debug_failed_logins >= CONFIG_APP_DEBUG_MQTT_MAX_FAILED_LOGINS) {
			debug_failed_logins = 0U;
			debug_locked_until_ms =
				now_ms + (int64_t)CONFIG_APP_DEBUG_MQTT_LOCKOUT_TIME_S *
					 1000;
			debug_publish_or_log("login lockout",
				debug_send_session_status("login",
							  debug_input.req_id, "",
							  "fail", "login_locked",
							  "too many failed logins; retry later"));
		} else {
			debug_publish_or_log("login failure",
				debug_send_session_status("login",
							  debug_input.req_id, "",
							  "fail",
							  "invalid_credentials",
							  "invalid username or password"));
		}
		LOG_WRN_RATELIMIT("MQTT debug login rejected");
		return;
	}

	debug_failed_logins = 0U;
	debug_locked_until_ms = 0;

	if (debug_lifecycle == DEBUG_LIFECYCLE_ACTIVE &&
	    strcmp(debug_session.login_req_id, debug_input.req_id) == 0) {
		uint32_t remaining = debug_remaining_ttl_s(now_ms);

		debug_publish_or_log("login retry",
			debug_send_login_ok(debug_input.req_id,
					    debug_session.id,
					    MAX(remaining, 1U)));
		return;
	}

	if (debug_pending_login) {
		debug_publish_or_log("login pending",
			debug_send_session_status("login", debug_input.req_id, "",
						  "fail", "login_in_progress",
						  "previous debug session is closing"));
		return;
	}

	ttl = debug_clamp_ttl((fields & BIT(DEBUG_FIELD_TTL_SECONDS)) != 0U ?
				      debug_input.ttl_seconds : 0U);

	if (debug_lifecycle == DEBUG_LIFECYCLE_DISABLED) {
		debug_start_session(debug_input.req_id, ttl, now_ms);
		return;
	}

	(void)snprintk(debug_pending_login_req_id,
		       sizeof(debug_pending_login_req_id), "%s",
		       debug_input.req_id);
	debug_pending_login_ttl_s = ttl;
	debug_pending_login = true;
	if (debug_lifecycle == DEBUG_LIFECYCLE_ACTIVE) {
		LOG_INF("Replacing active MQTT debug session");
		debug_begin_close(true);
	}
}

static void debug_handle_command(int64_t fields)
{
	char line[CONFIG_SHELL_CMD_BUFF_SIZE + 2U];
	size_t command_len;

	if (debug_lifecycle != DEBUG_LIFECYCLE_ACTIVE ||
	    !debug_session.active) {
		/* Keep the MQTT debug transport silent without a session. */
		return;
	}

	if ((fields & BIT(DEBUG_FIELD_REQ_ID)) == 0U ||
	    debug_input.req_id[0] == '\0' ||
	    (fields & BIT(DEBUG_FIELD_SESSION_ID)) == 0U ||
	    !debug_session_id_equal(debug_input.session_id)) {
		debug_publish_or_log("command rejected",
			debug_send_ack(debug_input.req_id,
				       debug_input.session_id, "fail",
				       "unauthorized",
				       "invalid debug session or request"));
		return;
	}

	if (debug_req_seen(debug_input.req_id)) {
		debug_publish_or_log("command retry",
			debug_send_ack(debug_input.req_id, debug_session.id,
				       "accepted", "", ""));
		return;
	}

	if ((fields & BIT(DEBUG_FIELD_CONTROL)) != 0U &&
	    strcmp(debug_input.control, "ctrl_c") == 0) {
		static const uint8_t ctrl_c = 0x03U;

		if (!debug_fifo_try_write(&debug_rx_fifo, &ctrl_c, 1U)) {
			debug_publish_or_log("command queue full",
				debug_send_ack(debug_input.req_id,
					       debug_session.id, "fail",
					       "queue_full",
					       "Shell input buffer is full"));
			return;
		}
		debug_remember_req(debug_input.req_id);
		debug_signal_rx_ready();
		debug_publish_or_log("command ack",
			debug_send_ack(debug_input.req_id, debug_session.id,
				       "accepted", "", ""));
		return;
	}

	if ((fields & BIT(DEBUG_FIELD_CMD)) == 0U) {
		debug_publish_or_log("command rejected",
			debug_send_ack(debug_input.req_id, debug_session.id,
				       "fail", "missing_cmd",
				       "missing cmd or ctrl_c control"));
		return;
	}

	command_len = strlen(debug_input.cmd);
	while (command_len > 0U &&
	       (debug_input.cmd[command_len - 1U] == '\r' ||
		debug_input.cmd[command_len - 1U] == '\n')) {
		debug_input.cmd[--command_len] = '\0';
	}
	if (command_len == 0U ||
	    command_len > (sizeof(line) - 2U)) {
		debug_publish_or_log("command rejected",
			debug_send_ack(debug_input.req_id, debug_session.id,
				       "fail", "invalid_command",
				       "cmd is empty or too long"));
		return;
	}

	(void)memcpy(line, debug_input.cmd, command_len);
	line[command_len] = '\r';
	line[command_len + 1U] = '\n';

	if (!debug_fifo_try_write(&debug_rx_fifo, (const uint8_t *)line,
				  command_len + 2U)) {
		debug_publish_or_log("command queue full",
			debug_send_ack(debug_input.req_id, debug_session.id,
				       "fail", "queue_full",
				       "Shell input buffer is full"));
		return;
	}

	debug_remember_req(debug_input.req_id);
	debug_signal_rx_ready();
	debug_publish_or_log("command ack",
		debug_send_ack(debug_input.req_id, debug_session.id,
			       "accepted", "", ""));
}

static void debug_handle_logout(int64_t fields)
{
	char session_id[DEBUG_SESSION_ID_MAX];
	int ret;

	if ((fields & BIT(DEBUG_FIELD_REQ_ID)) == 0U ||
	    debug_input.req_id[0] == '\0') {
		debug_publish_or_log("logout error",
			debug_send_session_status("logout", debug_input.req_id,
						  "", "fail", "missing_req_id",
						  "missing reqId"));
		return;
	}
	if (debug_lifecycle != DEBUG_LIFECYCLE_ACTIVE ||
	    (fields & BIT(DEBUG_FIELD_SESSION_ID)) == 0U ||
	    !debug_session_id_equal(debug_input.session_id)) {
		debug_publish_or_log("logout unauthorized",
			debug_send_session_status("logout", debug_input.req_id,
						  debug_input.session_id, "fail",
						  "unauthorized",
						  "invalid debug session"));
		return;
	}

	(void)snprintk(session_id, sizeof(session_id), "%s",
		       debug_session.id);
	debug_pending_login = false;
	debug_pending_login_req_id[0] = '\0';
	debug_begin_close(true);
	ret = debug_send_session_status("logout", debug_input.req_id,
					session_id, "ok", "", "logged out");
	debug_publish_or_log("logout response", ret);
	if (ret == 0) {
		LOG_INF("MQTT debug session closed");
	}
}

static void debug_handle_payload(char *payload, size_t len)
{
	int64_t fields;
	int64_t now_ms = k_uptime_get();

	memset(&debug_input, 0, sizeof(debug_input));
	debug_finish_close_if_ready(now_ms);
	debug_expire_if_needed(now_ms);

	fields = json_obj_parse(payload, len, debug_input_descr,
				ARRAY_SIZE(debug_input_descr), &debug_input);
	if (fields < 0) {
		debug_publish_or_log("invalid JSON",
			debug_send_session_status("error", "", "", "fail",
						  "invalid_json",
						  "invalid remote debug JSON"));
		return;
	}
	if ((fields & BIT(DEBUG_FIELD_TYPE)) == 0U ||
	    debug_input.type[0] == '\0') {
		debug_publish_or_log("missing type",
			debug_send_session_status("error", debug_input.req_id,
						  "", "fail", "missing_type",
						  "missing message type"));
		return;
	}

	for (char *p = debug_input.type; *p != '\0'; p++) {
		*p = (char)tolower((unsigned char)*p);
	}
	for (char *p = debug_input.event; *p != '\0'; p++) {
		*p = (char)tolower((unsigned char)*p);
	}
	for (char *p = debug_input.control; *p != '\0'; p++) {
		*p = (char)tolower((unsigned char)*p);
	}

	if (strcmp(debug_input.type, "session") == 0) {
		if (strcmp(debug_input.event, "login") == 0) {
			debug_handle_login(fields, now_ms);
		} else if (strcmp(debug_input.event, "logout") == 0) {
			debug_handle_logout(fields);
		} else {
			debug_publish_or_log("unsupported session event",
				debug_send_session_status("error",
							  debug_input.req_id, "",
							  "fail",
							  "unsupported_event",
							  "unsupported session event"));
		}
	} else if (strcmp(debug_input.type, "debug") == 0) {
		debug_handle_command(fields);
	} else {
		debug_publish_or_log("unsupported type",
			debug_send_session_status("error", debug_input.req_id,
						  "", "fail", "unsupported_type",
						  "unsupported message type"));
	}
}

static int debug_shell_transport_register(void)
{
	static const struct shell_backend_config_flags cfg_flags = {
		.insert_mode = false,
		.echo = false,
		.obscure = false,
		.mode_delete = true,
		.use_colors = false,
		.use_vt100 = false,
	};
	char account[DEBUG_USERNAME_MAX];
	int ret;

	ret = shell_init(&shell_debug, NULL, cfg_flags, false, 0U);
	if (ret != 0) {
		LOG_ERR("Cannot initialize MQTT debug shell: %d", ret);
		return ret;
	}

	debug_shell_log_backend_prepare();

	if (debug_build_username(account, sizeof(account)) == 0) {
		LOG_INF("MQTT debug shell ready (account %s, transport disabled)",
			account);
	} else {
		LOG_ERR("Cannot build MQTT debug account name");
	}

	return 0;
}

int car_debug_mqtt_bind(car_debug_mqtt_publish_t publish)
{
	if (publish == NULL) {
		return -EINVAL;
	}

	debug_publish_cb = publish;
	return 0;
}

void car_debug_mqtt_handle_payload(char *payload, size_t len)
{
	if (payload == NULL || len == 0U) {
		return;
	}
	debug_handle_payload(payload, len);
}

void car_debug_mqtt_poll(void)
{
	uint8_t chunk[CONFIG_APP_DEBUG_MQTT_CHUNK_SIZE + 1U];
	bool freed = false;
	int64_t now_ms = k_uptime_get();

	debug_finish_close_if_ready(now_ms);
	debug_expire_if_needed(now_ms);
	if (debug_lifecycle != DEBUG_LIFECYCLE_ACTIVE ||
	    !debug_session.active) {
		return;
	}

	for (size_t burst = 0U; burst < DEBUG_OUTPUT_BURST; burst++) {
		size_t len = debug_fifo_peek(&debug_tx_fifo, chunk,
					     CONFIG_APP_DEBUG_MQTT_CHUNK_SIZE);
		int ret;

		if (len == 0U) {
			break;
		}

		for (size_t i = 0U; i < len; i++) {
			if (chunk[i] == '\0') {
				chunk[i] = ' ';
			}
		}
		chunk[len] = '\0';

		ret = debug_send_chunk(debug_session.id,
				       debug_session.output_chunk_seq + 1U,
				       (const char *)chunk);
		if (ret != 0) {
			LOG_WRN_RATELIMIT("Cannot publish MQTT debug output: %d",
					  ret);
			break;
		}

		debug_fifo_discard(&debug_tx_fifo, len);
		debug_session.output_chunk_seq++;
		freed = true;
	}

	if (freed) {
		debug_signal_tx_ready();
	}
}

void car_debug_mqtt_on_disconnect(void)
{
	if (debug_lifecycle != DEBUG_LIFECYCLE_DISABLED) {
		debug_pending_login = false;
		debug_pending_login_req_id[0] = '\0';
		debug_begin_close(true);
		LOG_INF("MQTT debug session closed on disconnect");
	}
}

bool car_debug_mqtt_is_active(void)
{
	return debug_lifecycle != DEBUG_LIFECYCLE_DISABLED ||
	       debug_pending_login;
}

static int car_debug_mqtt_init(void)
{
	return debug_shell_transport_register();
}

SYS_INIT(car_debug_mqtt_init, APPLICATION, 95);
