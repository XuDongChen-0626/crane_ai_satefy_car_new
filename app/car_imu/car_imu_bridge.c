/*
 * car_imu_bridge.c - publish IMU roll/pitch (int32 millidegree) into the
 * Modbus input register table, following the craner_cv3d_gimbal convention:
 *
 *   input[ROLL_HIGH]  = int32 roll  high 16 bits
 *   input[ROLL_LOW]   = int32 roll  low  16 bits
 *   input[PITCH_HIGH] = int32 pitch high 16 bits
 *   input[PITCH_LOW]  = int32 pitch low  16 bits
 *
 * The IMU is a monitored module of the luffing-jib trolley: every successful
 * Modbus read is reported to the system health service, which owns the
 * online/offline state, the COIL_REG_IMU_IS_READABLE flag and the offline log
 * entries ("imu" category, no line per sample).
 */

#include <stdint.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "imu_sample_service.h"
#include "car_health.h"
#include "modbus_data_model.h"
#include "system_def.h"

LOG_MODULE_REGISTER(car_imu, CONFIG_LOG_DEFAULT_LEVEL);

static uint16_t high16(uint32_t value)
{
	return (uint16_t)(value >> 16);
}

static uint16_t low16(uint32_t value)
{
	return (uint16_t)value;
}

static void write_i32_input(uint16_t high_addr, uint16_t low_addr,
			    int32_t value)
{
	uint32_t bits = (uint32_t)value;
	int ret;

	ret = modbus_data_model_write_input(high_addr, high16(bits));
	if (ret != 0) {
		LOG_WRN_RATELIMIT("IMU input write failed addr=0x%04x: %d",
				  high_addr, ret);
		return;
	}
	ret = modbus_data_model_write_input(low_addr, low16(bits));
	if (ret != 0) {
		LOG_WRN_RATELIMIT("IMU input write failed addr=0x%04x: %d",
				  low_addr, ret);
	}
}

static void imu_sample_handler(const struct imu_sample *sample,
			       void *user_data)
{
	ARG_UNUSED(user_data);

	if (sample == NULL) {
		return;
	}

	if (!sample->online) {
		/* Nothing to publish: the health service times the IMU out
		 * (COIL_REG_IMU_IS_READABLE = 1 in the "imu" offline log
		 * category) once no successful sample arrives in time. */
		return;
	}

	/* Alive report: restarts the IMU offline timer of the health service. */
	sys_health_event_report(CAR_HEALTH_EVENT_IMU);

	write_i32_input(INPUT_REG_IMU_ROLL_HIGH, INPUT_REG_IMU_ROLL_LOW,
			sample->roll_mdeg);
	write_i32_input(INPUT_REG_IMU_PITCH_HIGH, INPUT_REG_IMU_PITCH_LOW,
			sample->pitch_mdeg);
}

static int car_imu_init(void)
{
	int ret;

	ret = imu_sample_service_register_handler(imu_sample_handler, NULL);
	if (ret != 0) {
		LOG_ERR("Failed to register IMU bridge handler: %d", ret);
		return ret;
	}

	LOG_INF("car IMU bridge ready: roll/pitch int32 millidegree "
		"-> input regs %u..%u",
		INPUT_REG_IMU_ROLL_HIGH, INPUT_REG_IMU_PITCH_LOW);
	return 0;
}

SYS_INIT(car_imu_init, APPLICATION, 96);
