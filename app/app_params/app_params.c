/*
 * Persistent product parameters for the car MQTT/HTTP OTA implementation.
 *
 * Values live in module/device_param_server and are persisted in the QSPI
 * param-store partition through Zephyr Settings/ZMS.
 */

#include "app_params.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "device_identity_service.h"
#include "device_param_server.h"

LOG_MODULE_REGISTER(app_params, CONFIG_LOG_DEFAULT_LEVEL);

#define APP_PARAM_DEVICE_NO CONFIG_APP_PARAM_DEVICE_NO_KEY
#define APP_PARAM_MQTT_SVR "mqtt.svr"
#define APP_PARAM_MQTT_PORT "mqtt.port"
#define APP_PARAM_MQTT_USER "mqtt.user"
#define APP_PARAM_MQTT_PSW "mqtt.psw"

#define APP_PARAM_VALUE_MAX 40U

static app_params_change_cb_t app_param_change_cb;
static void *app_param_change_user_data;

static int app_param_validate(const char *key, const char *value,
			      void *user_data)
{
	ARG_UNUSED(key);
	ARG_UNUSED(value);
	ARG_UNUSED(user_data);

	return 0;
}

static struct device_param_desc app_param_table[] = {
	{
		.key = APP_PARAM_DEVICE_NO,
		.type = DEVICE_PARAM_TYPE_STRING,
		.default_value = "",
		.flags = DEVICE_PARAM_F_PERSISTENT,
		.on_change = app_param_validate,
	},
	{
		.key = APP_PARAM_MQTT_SVR,
		.type = DEVICE_PARAM_TYPE_STRING,
		.default_value = CONFIG_APP_PARAM_MQTT_SERVER_DEFAULT,
		.flags = DEVICE_PARAM_F_PERSISTENT,
		.on_change = app_param_validate,
	},
	{
		.key = APP_PARAM_MQTT_PORT,
		.type = DEVICE_PARAM_TYPE_STRING,
		.default_value = CONFIG_APP_PARAM_MQTT_PORT_DEFAULT,
		.flags = DEVICE_PARAM_F_PERSISTENT,
		.on_change = app_param_validate,
	},
	{
		.key = APP_PARAM_MQTT_USER,
		.type = DEVICE_PARAM_TYPE_STRING,
		.default_value = CONFIG_APP_PARAM_MQTT_USER_DEFAULT,
		.flags = DEVICE_PARAM_F_PERSISTENT,
		.on_change = app_param_validate,
	},
	{
		.key = APP_PARAM_MQTT_PSW,
		.type = DEVICE_PARAM_TYPE_STRING,
		.default_value = CONFIG_APP_PARAM_MQTT_PASSWORD_DEFAULT,
		.flags = DEVICE_PARAM_F_PERSISTENT,
		.on_change = app_param_validate,
	},
};

static char app_param_device_no[APP_PARAM_VALUE_MAX];
static char app_param_device_tag[APP_PARAM_VALUE_MAX + 4U];
static char app_param_mqtt_svr[APP_PARAM_VALUE_MAX];
static char app_param_mqtt_port[APP_PARAM_VALUE_MAX];
static char app_param_mqtt_user[APP_PARAM_VALUE_MAX];
static char app_param_mqtt_psw[APP_PARAM_VALUE_MAX];
static char app_param_device_no_default[APP_PARAM_VALUE_MAX];
static bool app_param_device_no_provisioned;
static uint32_t app_param_saved_generation;

int app_params_register_change_cb(app_params_change_cb_t cb, void *user_data)
{
	app_param_change_cb = cb;
	app_param_change_user_data = user_data;

	return 0;
}

const char *app_params_device_no(void)
{
	return app_param_device_no;
}

bool app_params_device_no_is_provisioned(void)
{
	return app_param_device_no_provisioned;
}

const char *app_params_device_tag(void)
{
	return app_param_device_tag;
}

const char *app_params_mqtt_server(void)
{
	return app_param_mqtt_svr;
}

const char *app_params_mqtt_user(void)
{
	return app_param_mqtt_user;
}

const char *app_params_mqtt_password(void)
{
	return app_param_mqtt_psw;
}

uint16_t app_params_mqtt_port(void)
{
	char *end = NULL;
	long value;

	if (app_param_mqtt_port[0] == '\0') {
		return (uint16_t)atoi(CONFIG_APP_PARAM_MQTT_PORT_DEFAULT);
	}

	value = strtol(app_param_mqtt_port, &end, 10);
	if (end == app_param_mqtt_port || (end != NULL && *end != '\0') ||
	    value < 1 || value > 65535) {
		LOG_WRN("invalid %s \"%s\", using %s", APP_PARAM_MQTT_PORT,
			app_param_mqtt_port,
			CONFIG_APP_PARAM_MQTT_PORT_DEFAULT);
		return (uint16_t)atoi(CONFIG_APP_PARAM_MQTT_PORT_DEFAULT);
	}

	return (uint16_t)value;
}

bool app_params_key_is_secret(const char *key)
{
	static const char *const secret_tails[] = {
		"psw", "pwd", "pass", "password", "secret",
	};
	const char *tail;

	if (key == NULL) {
		return false;
	}

	tail = strrchr(key, '.');
	tail = (tail != NULL) ? &tail[1] : key;

	for (size_t i = 0U; i < ARRAY_SIZE(secret_tails); i++) {
		if (strcmp(tail, secret_tails[i]) == 0) {
			return true;
		}
	}

	return false;
}

int app_params_format_topic(const char *template, char *buf, size_t len)
{
	const char *device_tag;
	const char *src;
	char *dst;
	size_t remaining;
	bool replaced = false;

	if (template == NULL || buf == NULL || len == 0U) {
		return -EINVAL;
	}

	buf[0] = '\0';
	device_tag = app_params_device_tag();
	src = template;
	dst = buf;
	remaining = len;

	while (*src != '\0') {
		if (src[0] == '%' && src[1] == 's') {
			size_t tag_len = strlen(device_tag);

			if (replaced) {
				LOG_ERR("topic template \"%s\" must contain exactly one %%s",
					template);
				return -EINVAL;
			}
			if (tag_len + 1U > remaining) {
				goto overflow;
			}
			memcpy(dst, device_tag, tag_len);
			dst += tag_len;
			remaining -= tag_len;
			src += 2;
			replaced = true;
		} else if (src[0] == '%' && src[1] == '%') {
			if (remaining < 2U) {
				goto overflow;
			}
			*dst++ = '%';
			remaining--;
			src += 2;
		} else if (src[0] == '%') {
			LOG_ERR("topic template \"%s\" has unsupported %% format",
				template);
			return -EINVAL;
		} else {
			if (remaining < 2U) {
				goto overflow;
			}
			*dst++ = *src++;
			remaining--;
		}
	}

	if (!replaced) {
		LOG_ERR("topic template \"%s\" has no %%s for the device tag",
			template);
		return -EINVAL;
	}

	*dst = '\0';
	return 0;

overflow:
	LOG_ERR("topic \"%s\" for device \"%s\" does not fit in %u bytes",
		template, device_tag, (unsigned int)len);
	buf[0] = '\0';
	return -ENOMEM;
}

static void app_param_read(const char *key, char *buf, size_t len)
{
	if ((device_param_server_get(key, buf, len) != 0) ||
	    (buf[0] == '\0')) {
		buf[0] = '\0';
	}
}

static bool app_param_matches_saved(const char *key, const char *applied)
{
	char saved[APP_PARAM_VALUE_MAX];

	app_param_read(key, saved, sizeof(saved));

	return strcmp(saved, applied) == 0;
}

static bool app_params_saved_values_differ(void)
{
	return !app_param_matches_saved(APP_PARAM_DEVICE_NO,
					app_param_device_no) ||
	       !app_param_matches_saved(APP_PARAM_MQTT_SVR,
					app_param_mqtt_svr) ||
	       !app_param_matches_saved(APP_PARAM_MQTT_PORT,
					app_param_mqtt_port) ||
	       !app_param_matches_saved(APP_PARAM_MQTT_USER,
					app_param_mqtt_user) ||
	       !app_param_matches_saved(APP_PARAM_MQTT_PSW,
					app_param_mqtt_psw);
}

void app_params_refresh(void)
{
	const char *short_id;

	app_param_read(APP_PARAM_DEVICE_NO, app_param_device_no,
		       sizeof(app_param_device_no));
	app_param_read(APP_PARAM_MQTT_SVR, app_param_mqtt_svr,
		       sizeof(app_param_mqtt_svr));
	app_param_read(APP_PARAM_MQTT_PORT, app_param_mqtt_port,
		       sizeof(app_param_mqtt_port));
	app_param_read(APP_PARAM_MQTT_USER, app_param_mqtt_user,
		       sizeof(app_param_mqtt_user));
	app_param_read(APP_PARAM_MQTT_PSW, app_param_mqtt_psw,
		       sizeof(app_param_mqtt_psw));

	if (app_param_device_no[0] == '\0') {
		short_id = device_identity_get_short_id();
		(void)snprintk(app_param_device_no,
			       sizeof(app_param_device_no), "%s",
			       ((short_id != NULL) && (short_id[0] != '\0')) ?
					short_id : "unknown");
	}

	short_id = device_identity_get_short_id();
	app_param_device_no_provisioned =
		((short_id == NULL) || (short_id[0] == '\0') ||
		 (strcmp(app_param_device_no, short_id) != 0));

	(void)snprintk(app_param_device_tag, sizeof(app_param_device_tag),
		       "ais%s", app_param_device_no);
}

int app_params_sync_saved(void)
{
	struct device_param_status status;
	app_params_change_cb_t cb;
	void *cb_user_data;

	device_param_server_get_status(&status);
	if (status.save_count == app_param_saved_generation) {
		return 0;
	}

	app_param_saved_generation = status.save_count;
	if (!app_params_saved_values_differ()) {
		return 0;
	}

	app_params_refresh();

	cb = app_param_change_cb;
	cb_user_data = app_param_change_user_data;
	if (cb != NULL) {
		cb(cb_user_data);
	}

	LOG_INF("saved parameters changed, applying device.no=\"%s\" "
		"tag=\"%s\" broker=%s:%s", app_param_device_no,
		app_param_device_tag, app_param_mqtt_svr,
		app_param_mqtt_port);

	return 1;
}

int app_params_init(void)
{
	const char *short_id;
	struct device_param_status status;
	int ret;

	short_id = device_identity_get_short_id();
	(void)snprintk(app_param_device_no_default,
		       sizeof(app_param_device_no_default), "%s",
		       ((short_id != NULL) && (short_id[0] != '\0')) ?
			       short_id : "unknown");
	app_param_table[0].default_value = app_param_device_no_default;

	ret = device_param_server_register_table(app_param_table,
						 ARRAY_SIZE(app_param_table));
	if (ret != 0) {
		LOG_ERR("parameter table rejected: %d", ret);
		return ret;
	}

	app_params_refresh();
	device_param_server_get_status(&status);
	app_param_saved_generation = status.save_count;

	LOG_INF("parameters ready (device.no=\"%s\", tag=\"%s\", broker=%s:%s)",
		app_param_device_no, app_param_device_tag, app_param_mqtt_svr,
		app_param_mqtt_port);

	if (!app_params_device_no_is_provisioned()) {
		LOG_WRN("device.no not provisioned, using hardware short id "
			"\"%s\" (tag %s)", app_param_device_no,
			app_param_device_tag);
	}

	return 0;
}

static int app_params_sys_init(void)
{
	return app_params_init();
}

SYS_INIT(app_params_sys_init, POST_KERNEL, 90);
