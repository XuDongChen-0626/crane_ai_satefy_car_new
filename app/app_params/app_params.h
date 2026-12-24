#ifndef APP_PARAMS_H_
#define APP_PARAMS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Persistent car parameter table:
 *
 *   device.no   factory device number used in MQTT topics and client id
 *   mqtt.svr    broker address
 *   mqtt.port   broker port
 *   mqtt.user   broker user name
 *   mqtt.psw    broker password (never logged)
 */

typedef void (*app_params_change_cb_t)(void *user_data);

int app_params_init(void);
void app_params_refresh(void);
int app_params_register_change_cb(app_params_change_cb_t cb, void *user_data);
int app_params_sync_saved(void);

const char *app_params_device_no(void);
bool app_params_device_no_is_provisioned(void);
const char *app_params_device_tag(void);

const char *app_params_mqtt_server(void);
uint16_t app_params_mqtt_port(void);
const char *app_params_mqtt_user(void);
const char *app_params_mqtt_password(void);

int app_params_format_topic(const char *template, char *buf, size_t len);
bool app_params_key_is_secret(const char *key);

#endif /* APP_PARAMS_H_ */
