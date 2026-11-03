/*
 * Zephyr Modbus RTU client used by BMS and MPPT.
 *
 * BMS (unit 2) and MPPT (unit 1) share uart7 at 9600 baud. The uart7
 * "zephyr,modbus-serial" DTS child owns the RS-485 direction pin and the
 * protocol stack handles CRC, RTU frame timing, and serialized access to
 * the shared interface.
 */
#include "modbus_rtu_master.h"

#include "system_def.h"

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/logging/log.h>
#include <zephyr/modbus/modbus.h>

LOG_MODULE_REGISTER(car_modbus_master, CONFIG_LOG_DEFAULT_LEVEL);

#define BMS_MPPT_MODBUS_NODE DT_NODELABEL(bms_mppt_modbus)
#define BMS_MPPT_MODBUS_RX_TIMEOUT_US 1000000U

static int bms_mppt_modbus_iface = -ENODEV;
static bool bms_mppt_modbus_ready;

int init_modbus_master(void)
{
	const struct modbus_iface_param param = {
		.mode = MODBUS_MODE_RTU,
		.rx_timeout = BMS_MPPT_MODBUS_RX_TIMEOUT_US,
		.serial = {
			.baud = 9600U,
			.parity = UART_CFG_PARITY_NONE,
			.stop_bits = UART_CFG_STOP_BITS_1,
		},
	};
	int rc;

	if (bms_mppt_modbus_ready) {
		return 0;
	}

	bms_mppt_modbus_iface =
		modbus_iface_get_by_name(DEVICE_DT_NAME(BMS_MPPT_MODBUS_NODE));
	if (bms_mppt_modbus_iface < 0) {
		rc = bms_mppt_modbus_iface;
		LOG_ERR("BMS/MPPT Modbus interface not found: %d", rc);
		return rc;
	}

	rc = modbus_init_client(bms_mppt_modbus_iface, param);
	if (rc != 0) {
		LOG_ERR("BMS/MPPT Modbus client init failed: %d", rc);
		return rc;
	}

	bms_mppt_modbus_ready = true;

	LOG_INF("Zephyr Modbus RTU client ready on uart7 (9600 8N1)");
	return 0;
}

int bms_modbus_read_holding_reg(uint16_t reg_addr, uint16_t *value)
{
	if (value == NULL) {
		return -EINVAL;
	}
	if (!bms_mppt_modbus_ready) {
		return -ENODEV;
	}

	return modbus_read_holding_regs(bms_mppt_modbus_iface, SLAVE_BMS_ID,
					reg_addr, value, 1U);
}

int mppt_modbus_read_input_reg(uint16_t reg_addr, uint16_t *value)
{
	if (value == NULL) {
		return -EINVAL;
	}
	if (!bms_mppt_modbus_ready) {
		return -ENODEV;
	}

	return modbus_read_input_regs(bms_mppt_modbus_iface, SLAVE_MPPT_ID,
				      reg_addr, value, 1U);
}
