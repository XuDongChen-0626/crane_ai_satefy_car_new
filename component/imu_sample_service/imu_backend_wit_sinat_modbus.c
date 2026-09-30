/*
 * imu_backend_wit_sinat_modbus.c - WIT-SINAT IMU over Zephyr Modbus RTU.
 *
 * The IMU exposes roll/pitch angle words at holding registers 0x003D and
 * 0x003E on the Modbus RTU interface named by CONFIG_IMU_MODBUS_IFACE_NAME
 * (default "imu-modbus", mapped to uart8 PE0/PE1 at 9600 baud).
 */

#include "imu_backend.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/logging/log.h>
#include <zephyr/modbus/modbus.h>

LOG_MODULE_REGISTER(imu_backend, CONFIG_LOG_DEFAULT_LEVEL);

#define WIT_SINAT_ANGLE_REG_START 0x003d
#define WIT_SINAT_ANGLE_REG_COUNT 2

static int wit_sinat_modbus_iface = -1;
static bool wit_sinat_modbus_ready;

const char *imu_backend_name(void)
{
	return "wit_sinat_modbus";
}

int imu_backend_init(void)
{
	const struct modbus_iface_param param = {
		.mode = MODBUS_MODE_RTU,
		.rx_timeout = CONFIG_IMU_MODBUS_RX_TIMEOUT_US,
		.serial = {
			.baud = CONFIG_IMU_MODBUS_BAUD,
			.parity = UART_CFG_PARITY_NONE,
			.stop_bits = UART_CFG_STOP_BITS_1,
		},
	};
	int ret;

	if (wit_sinat_modbus_ready) {
		return 0;
	}

	wit_sinat_modbus_iface =
		modbus_iface_get_by_name(CONFIG_IMU_MODBUS_IFACE_NAME);
	if (wit_sinat_modbus_iface < 0) {
		LOG_ERR("IMU Modbus interface not found: %s",
			CONFIG_IMU_MODBUS_IFACE_NAME);
		return wit_sinat_modbus_iface;
	}

	ret = modbus_init_client(wit_sinat_modbus_iface, param);
	if (ret != 0) {
		LOG_ERR("IMU Modbus client init failed: iface=%s err=%d",
			CONFIG_IMU_MODBUS_IFACE_NAME, ret);
		return ret;
	}

	LOG_INF("WIT-SINAT Modbus RTU backend: iface=%s unit=0x%02x "
		"baud=%d timeout=%u us",
		CONFIG_IMU_MODBUS_IFACE_NAME,
		CONFIG_IMU_MODBUS_UNIT_ID,
		CONFIG_IMU_MODBUS_BAUD,
		CONFIG_IMU_MODBUS_RX_TIMEOUT_US);

	wit_sinat_modbus_ready = true;
	return 0;
}

int imu_backend_fetch(struct imu_backend_sample *sample)
{
	uint16_t regs[WIT_SINAT_ANGLE_REG_COUNT];
	int ret;

	if (sample == NULL) {
		return -EINVAL;
	}
	if (wit_sinat_modbus_iface < 0) {
		return -ENODEV;
	}

	ret = modbus_read_holding_regs(wit_sinat_modbus_iface,
				       CONFIG_IMU_MODBUS_UNIT_ID,
				       WIT_SINAT_ANGLE_REG_START,
				       regs,
				       ARRAY_SIZE(regs));
	if (ret != 0) {
		return ret;
	}

	sample->roll_raw = (int16_t)regs[0];
	sample->pitch_raw = (int16_t)regs[1];
	return 0;
}
