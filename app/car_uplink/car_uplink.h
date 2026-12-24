#ifndef CAR_UPLINK_H_
#define CAR_UPLINK_H_

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum car_uplink_state {
	CAR_UPLINK_LOCAL_DOWN = 0,
	CAR_UPLINK_HOST_DOWN,
	CAR_UPLINK_HOST_STABILIZING,
	CAR_UPLINK_HOST_UP,
};

enum car_uplink_state car_uplink_get_state(void);
bool car_uplink_is_local_ready(void);
bool car_uplink_is_host_ready(void);
const char *car_uplink_state_name(enum car_uplink_state state);

#ifdef __cplusplus
}
#endif

#endif /* CAR_UPLINK_H_ */
