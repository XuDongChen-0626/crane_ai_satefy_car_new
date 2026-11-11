/*
 * car_laser.c - SFA1000A laser rangefinder polling (uart6 / usart2).
 * Ported from app_laser.c of the CubeMX firmware.
 */
#include "car_laser.h"

#include <zephyr/kernel.h>

#include "car_health.h"
#include "laser_serial.h"
#include "modbus_data_model.h"
#include "system_def.h"
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_laser, CONFIG_LOG_DEFAULT_LEVEL);

static const uint8_t laser_single_cmd[8] = {0x55, 0xAA, 0x88, 0xFF, 0xFF, 0xFF, 0xFF, 0x84};

struct laser_config {
	enum laser_serial_id id;
	uint16_t input_reg_add;
	uint16_t health_event;
};

static const struct laser_config laser_configs[] = {
	{
		.id = LASER_SERIAL_1,
		.input_reg_add = INPUT_REG_LASER_01_DISTANCE,
		.health_event = CAR_HEALTH_EVENT_LASER1,
	},
	{
		.id = LASER_SERIAL_2,
		.input_reg_add = INPUT_REG_LASER_02_DISTANCE,
		.health_event = CAR_HEALTH_EVENT_LASER2,
	},
};

static void process_single_laser(const struct laser_config *config)
{
	uint8_t frame[LASER_SERIAL_FRAME_SIZE];
	const char *name = laser_serial_name(config->id);
	int rc;

	rc = laser_serial_read_frame(config->id, frame);
	if (rc < 0) {
		LOG_WRN_RATELIMIT("[%s] serial read failed: %d", name, rc);
		return;
	}
	if (rc == 0) {
		LOG_WRN_RATELIMIT("[%s] No valid frame, waiting for health "
				  "offline detection",
				  name);
		return;
	}

	sys_health_event_report(config->health_event);
	if (frame[3] == 1U) {
		uint16_t distance = (uint16_t)((frame[5] << 8) | frame[6]);

		LOG_DBG_RATELIMIT("[%s] Range Success: %d m", name, distance);
		(void)modbus_data_model_write_input(config->input_reg_add, distance);
	} else {
		LOG_DBG_RATELIMIT("[%s] Measure Failed, write 0m", name);
		(void)modbus_data_model_write_input(config->input_reg_add, 0U);
	}
}

static void request_measurement(enum laser_serial_id id)
{
	const int rc = laser_serial_send(id, laser_single_cmd, sizeof(laser_single_cmd));

	if (rc != 0) {
		LOG_WRN_RATELIMIT("[%s] command send failed: %d",
				  laser_serial_name(id), rc);
	}
}

static void process_laser_logic(void)
{
	if (is_power_sleep_flag == 1U) {
		return;
	}

	for (size_t i = 0U; i < ARRAY_SIZE(laser_configs); i++) {
		request_measurement(laser_configs[i].id);
	}

	for (size_t i = 0U; i < ARRAY_SIZE(laser_configs); i++) {
		process_single_laser(&laser_configs[i]);
	}
}

static void car_laser_thread(void *a, void *b, void *c)
{
	(void)a;
	(void)b;
	(void)c;

	for (;;) {
		process_laser_logic();
		k_msleep(1000);
	}
}

K_THREAD_STACK_DEFINE(car_laser_stack, 4096);
static struct k_thread car_laser_thread_obj;

void car_laser_start(void)
{
	const int rc = laser_serial_init();

	if (rc != 0) {
		LOG_ERR("Laser UART initialization failed: %d", rc);
	}

	k_thread_create(&car_laser_thread_obj, car_laser_stack,
			K_THREAD_STACK_SIZEOF(car_laser_stack), car_laser_thread, NULL, NULL, NULL,
			K_PRIO_PREEMPT(3), 0, K_NO_WAIT);
	k_thread_name_set(&car_laser_thread_obj, "LaserTask");
}
