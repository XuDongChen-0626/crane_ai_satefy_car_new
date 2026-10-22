/*
 * car_imu_bridge.c - publish IMU roll/pitch (int32 millidegree) into the
 * Modbus input register table.
 *
 * The shared IMU service owns one sampling thread. This product application
 * supplies the WIT Modbus backend configuration, starts that instance, and
 * bridges successful samples into the car health service and input registers.
 */

#include <stdint.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "imu_sample_service.h"
#include "wit_imu_modbus.h"
#include "car_health.h"
#include "modbus_data_model.h"
#include "system_def.h"

LOG_MODULE_REGISTER(car_imu, CONFIG_LOG_DEFAULT_LEVEL);

static struct imu_sample_service car_imu_service;
static struct wit_imu_modbus_client car_imu_client = {
	.iface = -1,
};

static const struct wit_imu_modbus_config car_imu_backend_config = {
	.iface_name = CONFIG_IMU_MODBUS_IFACE_NAME,
	.model = WIT_IMU_MODBUS_MODEL_STANDARD_PRECISION,
	.unit_id = CONFIG_IMU_MODBUS_UNIT_ID,
	.baud = CONFIG_IMU_MODBUS_BAUD,
	.rx_timeout_us = CONFIG_IMU_MODBUS_RX_TIMEOUT_US,
};

static const struct imu_sample_service_config car_imu_config = {
	.name = "car_imu",
	.iface_name = CONFIG_IMU_MODBUS_IFACE_NAME,
	.period_ms = CONFIG_IMU_SAMPLE_PERIOD_MS,
	.start_delay_ms = 0U,
	.backend = &wit_imu_modbus_backend,
	.backend_client = &car_imu_client,
	.backend_config = &car_imu_backend_config,
};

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

static void imu_sample_handler(struct imu_sample_service *service, int err,
			       const struct imu_sample_service_sample *sample,
			       void *user_data)
{
	ARG_UNUSED(service);
	ARG_UNUSED(user_data);

	if (err != 0 || sample == NULL || !sample->online) {
		/* The health service times out the IMU and publishes the
		 * offline sentinel once no successful sample arrives. */
		return;
	}

	sys_health_event_report(CAR_HEALTH_EVENT_IMU);

	write_i32_input(INPUT_REG_IMU_ROLL_HIGH, INPUT_REG_IMU_ROLL_LOW,
			sample->roll_mdeg);
	write_i32_input(INPUT_REG_IMU_PITCH_HIGH, INPUT_REG_IMU_PITCH_LOW,
			sample->pitch_mdeg);
}

static int car_imu_init(void)
{
	int ret;

	ret = imu_sample_service_start(&car_imu_service, &car_imu_config,
				       imu_sample_handler, NULL);
	if (ret != 0) {
		LOG_ERR("Failed to start IMU sample service: %d", ret);
		return ret;
	}

	LOG_INF("car IMU bridge ready: roll/pitch int32 millidegree "
		"-> input regs %u..%u",
		INPUT_REG_IMU_ROLL_HIGH, INPUT_REG_IMU_PITCH_LOW);
	return 0;
}

SYS_INIT(car_imu_init, APPLICATION, 96);
