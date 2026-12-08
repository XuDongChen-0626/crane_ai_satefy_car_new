/*
 * car_task.c - application threads (replaces app_car_task.c + freertos.c).
 */
#include "car_task.h"

#include "system_def.h"
#ifndef CONFIG_SYS_HEALTH_LED_INDICATOR_BACKEND
#include "board.h"
#endif

#include "car_laser.h"
#include "car_supervisor.h"
#include "car_bms_mppt.h"
#include "car_rtc.h"
#include "modbus_rtu_master.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_task, CONFIG_LOG_DEFAULT_LEVEL);


/* Shared runtime flags (old sys_def.c globals). */
volatile uint8_t is_power_sleep_flag = 0;
volatile uint8_t is_ota_updating = 0;
uint16_t car_main_status = 1;

/*
 * With the health LED backend enabled, system_health_service owns
 * heartbeat-led and selects the startup, normal and offline-event patterns.
 * Keep the old thread only as a fallback for builds that explicitly disable
 * that backend; both producers must never run at the same time.
 */
#ifndef CONFIG_SYS_HEALTH_LED_INDICATOR_BACKEND
K_THREAD_STACK_DEFINE(heart_led_stack, 1024);
static struct k_thread heart_led_thread_obj;

static void heart_led_thread(void *a, void *b, void *c)
{
	(void)a; (void)b; (void)c;

	for (;;) {
		gpio_pin_toggle_dt(&heartbeat_led_gpio);
		k_msleep(1000);
	}
}

static void heart_led_start(void)
{
	k_thread_create(&heart_led_thread_obj, heart_led_stack,
			K_THREAD_STACK_SIZEOF(heart_led_stack),
			heart_led_thread, NULL, NULL, NULL,
			K_PRIO_PREEMPT(6), 0, K_NO_WAIT);
	k_thread_name_set(&heart_led_thread_obj, "HeartLedTask");
}
#endif

void init_app_car_task(void)
{
	LOG_INF("[CAR] starting application threads");

#if defined(CONFIG_CAR_ENABLE_BMS_MPPT)
	if (init_modbus_master() != 0) {
		LOG_ERR("BMS/MPPT Modbus initialization failed; health checks "
			"will remain offline");
	}
	car_bms_mppt_start();
#endif

#if defined(CONFIG_CAR_ENABLE_RTC_SCHEDULE)
	car_rtc_start();
#endif

	car_laser_start();
	car_supervisor_start();
#ifndef CONFIG_SYS_HEALTH_LED_INDICATOR_BACKEND
	heart_led_start();
#endif

	LOG_INF("[CAR] application threads started");
}
