/*
 * car_health.h - product health event IDs for the system_health_service.
 *
 * Event 1 is reserved by SYS_HEALTH_EVENT_SYSTEM_PROTECT; product events
 * start at 2.
 */

#ifndef CAR_HEALTH_H_
#define CAR_HEALTH_H_

#include <stdbool.h>

#include "system_health_service.h"

enum car_health_event {
	CAR_HEALTH_EVENT_NET_PROBE = 2U, /* ICMP watchdog probe */
	CAR_HEALTH_EVENT_BMS = 3U,
	CAR_HEALTH_EVENT_MPPT = 4U,
	CAR_HEALTH_EVENT_LASER1 = 5U,
	CAR_HEALTH_EVENT_LASER2 = 6U,
	CAR_HEALTH_EVENT_CCTV = 7U,
	CAR_HEALTH_EVENT_BRIDGE = 8U,
	CAR_HEALTH_EVENT_IMU = 9U,       /* luffing-jib trolley only */
};

/** Disable/enable field events while the device is in sleep mode. */
void car_health_sleep_update(bool sleeping);

/*
 * Pause field-health monitoring while the HTTP worker is writing slot1.
 * The network supervisor and RTC scheduler also observe is_ota_updating.
 */
void car_health_ota_begin(void);
void car_health_ota_end(void);

#endif /* CAR_HEALTH_H_ */
