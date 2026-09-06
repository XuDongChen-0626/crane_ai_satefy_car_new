/*
 * car_imu_bridge.c - publish IMU roll/pitch (int32 millidegree) into the
 * Modbus input register table, following the craner_cv3d_gimbal convention:
 *
 *   input[ROLL_HIGH]  = int32 roll  high 16 bits
 *   input[ROLL_LOW]   = int32 roll  low  16 bits
 *   input[PITCH_HIGH] = int32 pitch high 16 bits
 *   input[PITCH_LOW]  = int32 pitch low  16 bits
 *
 * Offline log records only online/offline transitions, not every sample.
 */

#include <stdint.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "imu_sample_service.h"
#include "modbus_data_model.h"
#include "system_def.h"

#if defined(CONFIG_OFFLINE_LOG_SERVICE)
#include "offline_log_service.h"
#endif

LOG_MODULE_REGISTER(car_imu, CONFIG_LOG_DEFAULT_LEVEL);

static bool imu_was_online;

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

	if (sample->online) {
#if defined(CONFIG_OFFLINE_LOG_SERVICE)
		if (!imu_was_online) {
			imu_was_online = true;
			(void)offline_log_event(OFFLINE_LOG_CAT_SYSTEM,
						OFFLINE_LOG_LEVEL_INF,
						"IMU online");
		}
#else
		imu_was_online = true;
#endif
		write_i32_input(INPUT_REG_IMU_ROLL_HIGH,
				INPUT_REG_IMU_ROLL_LOW,
				sample->roll_mdeg);
		write_i32_input(INPUT_REG_IMU_PITCH_HIGH,
				INPUT_REG_IMU_PITCH_LOW,
				sample->pitch_mdeg);
	} else {
#if defined(CONFIG_OFFLINE_LOG_SERVICE)
		if (imu_was_online) {
			imu_was_online = false;
			(void)offline_log_event(OFFLINE_LOG_CAT_SYSTEM,
						OFFLINE_LOG_LEVEL_WRN,
						"IMU offline reason=modbus "
						"read failed err=%d",
						sample->last_error);
		}
#else
		imu_was_online = false;
#endif
	}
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
