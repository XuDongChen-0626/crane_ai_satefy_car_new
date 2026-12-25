#ifndef CAR_DEBUG_MQTT_H_
#define CAR_DEBUG_MQTT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*car_debug_mqtt_publish_t)(const char *payload, size_t len);

int car_debug_mqtt_bind(car_debug_mqtt_publish_t publish);
void car_debug_mqtt_handle_payload(char *payload, size_t len);
void car_debug_mqtt_poll(void);
void car_debug_mqtt_on_disconnect(void);
bool car_debug_mqtt_is_active(void);

#ifdef __cplusplus
}
#endif

#endif /* CAR_DEBUG_MQTT_H_ */
