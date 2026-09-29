/*
 * modbus_rtu_master.c - Zephyr Modbus RTU master port.
 * BMS (slave 2) and MPPT (slave 1) share uart7 at 9600 baud.
 */
#include "modbus_rtu_master.h"

#include "board.h"
#include "system_def.h"
#include "am_modbus_port.h"

#include <string.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_modbus_master, CONFIG_LOG_DEFAULT_LEVEL);


static modbus_uart_t modbus_uart7 = {
	.dev = DEVICE_DT_GET(DT_NODELABEL(uart7)),
	.baudrate = 9600U,
	/* V3: RS485 #3 (flat-top board) needs explicit direction control on
	 * PG10; high = transmit, low = receive. */
	.en_gpio = &bms_rs485_re_gpio,
};

modbusHandler_t bms_mppt_master;
uint16_t modbus_master_buf[128] __dtcm_noinit_section;

void init_modbus_master(void)
{
	memset(modbus_master_buf, 0, sizeof(modbus_master_buf));

	bms_mppt_master.uModbusType = MB_MASTER;
	bms_mppt_master.port = &modbus_uart7;
	bms_mppt_master.u8id = 0;
	bms_mppt_master.u16timeOut = 500;
	bms_mppt_master.en_gpio = &bms_rs485_re_gpio;
	bms_mppt_master.u16regs = modbus_master_buf;
	bms_mppt_master.u16regsize = sizeof(modbus_master_buf) / sizeof(modbus_master_buf[0]);
	bms_mppt_master.xTypeHW = USART_HW;

	ModbusInit(&bms_mppt_master);
	ModbusStart(&bms_mppt_master);

	LOG_INF("modbus RTU master (BMS+MPPT) initialized on uart7");
}
