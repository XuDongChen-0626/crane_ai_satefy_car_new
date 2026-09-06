/*
 * car_bms_mppt.c - BMS + MPPT polling thread (Modbus RTU master, uart7).
 * Ported from app_bms.c + app_mppt.c of the CubeMX firmware.
 */
#include "car_bms_mppt.h"

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>

#include "Modbus.h"
#include "osal_zephyr.h"
#include "modbus_data_model.h"
#include "system_def.h"
#include "modbus_rtu_master.h"
#include "offline_log_service.h"
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_bms_mppt, CONFIG_LOG_DEFAULT_LEVEL);


typedef enum {
	READ_BATT_LEVEL = 0,
	READ_REMAIN_DISCHARGE,
	READ_REMAIN_CHARGE,
	READ_TOTAL_VOLTAGE,
	READ_TOTAL_CURRENT,
	READ_MSG_COUNT
} BmsReadMsgIdx_t;

typedef enum {
	READ_MPPT_CHARGE_STATUS = 0,
	READ_MPPT_MSG_COUNT
} MpptReadMsgIdx_t;

typedef enum {
	MPPT_CHARGE_STATUS_NOT_CHARGING = 0,
	MPPT_CHARGE_STATUS_CHARGING = 1,
	MPPT_CHARGE_STATUS_ERROR = 2,
	MPPT_CHARGE_STATUS_NA = 3
} MpptChargeStatus_t;

static uint16_t bms_read_results[READ_MSG_COUNT] __dtcm_noinit_section;
static uint16_t mppt_read_results[READ_MPPT_MSG_COUNT] __dtcm_noinit_section;

static modbus_t bms_read_telegrams[READ_MSG_COUNT] = {
	[READ_BATT_LEVEL] = {.u8id = SLAVE_BMS_ID, .u8fct = MB_FC_READ_REGISTERS,
			     .u16RegAdd = REG_BATTERY_LEVEL, .u16CoilsNo = 1,
			     .u16reg = &bms_read_results[READ_BATT_LEVEL]},
	[READ_REMAIN_DISCHARGE] = {.u8id = SLAVE_BMS_ID, .u8fct = MB_FC_READ_REGISTERS,
				   .u16RegAdd = REG_REMAIN_DISCHARGE, .u16CoilsNo = 1,
				   .u16reg = &bms_read_results[READ_REMAIN_DISCHARGE]},
	[READ_REMAIN_CHARGE] = {.u8id = SLAVE_BMS_ID, .u8fct = MB_FC_READ_REGISTERS,
				.u16RegAdd = REG_REMAIN_CHARGE, .u16CoilsNo = 1,
				.u16reg = &bms_read_results[READ_REMAIN_CHARGE]},
	[READ_TOTAL_VOLTAGE] = {.u8id = SLAVE_BMS_ID, .u8fct = MB_FC_READ_REGISTERS,
				.u16RegAdd = REG_TOTAL_VOLTAGE, .u16CoilsNo = 1,
				.u16reg = &bms_read_results[READ_TOTAL_VOLTAGE]},
	[READ_TOTAL_CURRENT] = {.u8id = SLAVE_BMS_ID, .u8fct = MB_FC_READ_REGISTERS,
				.u16RegAdd = REG_TOTAL_CURRENT, .u16CoilsNo = 1,
				.u16reg = &bms_read_results[READ_TOTAL_CURRENT]},
};

static modbus_t mppt_read_telegrams[READ_MPPT_MSG_COUNT] = {
	[READ_MPPT_CHARGE_STATUS] = {.u8id = SLAVE_MPPT_ID,
				     .u8fct = MB_FC_READ_INPUT_REGISTER,
				     .u16RegAdd = REG_MPPT_DEVICE_STATUS, .u16CoilsNo = 1,
				     .u16reg = &mppt_read_results[READ_MPPT_CHARGE_STATUS]},
};

static uint16_t discharge_samples[BMS_SAMPLE_BUFFER_SIZE] __dtcm_noinit_section;
static uint16_t charge_samples[BMS_SAMPLE_BUFFER_SIZE] __dtcm_noinit_section;
static uint8_t discharge_idx;
static uint8_t discharge_count;
static uint8_t charge_idx;
static uint8_t charge_count;

/* Cached online state used to log only real online/offline transitions. */
static bool bms_online;
static bool mppt_online;

static MpptChargeStatus_t parse_mppt_charge_status(uint16_t reg_3201_val)
{
	MpptChargeStatus_t final_status = MPPT_CHARGE_STATUS_NA;
	uint8_t charge_state = (uint8_t)((reg_3201_val >> 2) & 0x03U);
	uint8_t input_voltage_state = (uint8_t)((reg_3201_val >> 14) & 0x03U);
	uint8_t hardware_errors = (uint8_t)((reg_3201_val >> 10) & 0x0FU);

	if (input_voltage_state == 2U || input_voltage_state == 3U ||
	    hardware_errors != 0U) {
		final_status = MPPT_CHARGE_STATUS_ERROR;
	} else if (charge_state == 0U) {
		final_status = MPPT_CHARGE_STATUS_NOT_CHARGING;
	} else if (charge_state >= 1U && charge_state <= 3U) {
		final_status = MPPT_CHARGE_STATUS_CHARGING;
	}

	return final_status;
}

static void process_mppt_logic(void)
{
	static uint32_t last_8s;
	uint32_t now = k_uptime_get_32();

	if (is_power_sleep_flag == 1U) {
		return;
	}

	if (now - last_8s >= 8000U) {
		last_8s = now;

		ModbusQuery(&bms_mppt_master, mppt_read_telegrams[READ_MPPT_CHARGE_STATUS]);
		if (osal_notify_wait(osal_notify_current(),
				     MODBUS_WAIT_TIMEOUT_MS) == OP_OK_QUERY) {
			MpptChargeStatus_t status;

			offline_log_transition(OFFLINE_LOG_CAT_MPPT,
					       OFFLINE_LOG_LEVEL_INF,
					       &mppt_online, true,
					       "MPPT online", NULL);

			(void)modbus_data_model_write_coil(COIL_REG_MPPT_IS_READABLE, 0);
			status = parse_mppt_charge_status(
				mppt_read_results[READ_MPPT_CHARGE_STATUS]);
			(void)modbus_data_model_write_input(INPUT_REG_MPPT_CHARGE_STATUS,
							  (uint16_t)status);
	LOG_DBG_RATELIMIT("MPPT Charge Status = %d (Raw Reg: %04X)",
			     (int)status, mppt_read_results[READ_MPPT_CHARGE_STATUS]);
		} else {
			(void)modbus_data_model_write_input(INPUT_REG_MPPT_CHARGE_STATUS,
							  0xFFFFU);
			(void)modbus_data_model_write_coil(COIL_REG_MPPT_IS_READABLE, 1);
			offline_log_transition(OFFLINE_LOG_CAT_MPPT,
					       OFFLINE_LOG_LEVEL_WRN,
					       &mppt_online, false, NULL,
					       "MPPT offline reason=modbus "
					       "query timeout");
			LOG_ERR("MPPT Charge Status read fail");
		}
	}
}

static void process_bms_logic(void)
{
	static uint32_t last_500ms;
	static uint32_t last_7s;
	static uint32_t last_11s;
	uint32_t now = k_uptime_get_32();
	int err1, err2, err;

	if (is_power_sleep_flag == 1U) {
		return;
	}

	/* Sample discharge / charge remaining time every 500 ms. */
	if (now - last_500ms >= 500U) {
		uint16_t val;

		last_500ms = now;

		ModbusQuery(&bms_mppt_master,
			    bms_read_telegrams[READ_REMAIN_DISCHARGE]);
		err1 = (int)osal_notify_wait(osal_notify_current(),
					     MODBUS_WAIT_TIMEOUT_MS);
		if (err1 == OP_OK_QUERY) {
			val = bms_read_results[READ_REMAIN_DISCHARGE];
			if (val != 0xFFFFU) {
				discharge_samples[discharge_idx % BMS_SAMPLE_VALID_COUNT] = val;
				discharge_idx++;
				if (discharge_count < BMS_SAMPLE_VALID_COUNT) {
					discharge_count++;
				}
			}
		} else {
			LOG_ERR("READ_REMAIN_DISCHARGE read fail: %d", err1);
		}

		ModbusQuery(&bms_mppt_master, bms_read_telegrams[READ_REMAIN_CHARGE]);
		err2 = (int)osal_notify_wait(osal_notify_current(),
					     MODBUS_WAIT_TIMEOUT_MS);
		if (err2 == OP_OK_QUERY) {
			val = bms_read_results[READ_REMAIN_CHARGE];
			if (val != 0xFFFFU) {
				charge_samples[charge_idx % BMS_SAMPLE_VALID_COUNT] = val;
				charge_idx++;
				if (charge_count < BMS_SAMPLE_VALID_COUNT) {
					charge_count++;
				}
			}
		} else {
			LOG_ERR("BMS charge time read fail: %d", err2);
		}
	}

	/* Battery level + average remaining times every 11 s. */
	if (now - last_11s >= 11000U) {
		uint32_t sum;

		last_11s = now;

		ModbusQuery(&bms_mppt_master, bms_read_telegrams[READ_BATT_LEVEL]);
		err = (int)osal_notify_wait(osal_notify_current(),
					    MODBUS_WAIT_TIMEOUT_MS);
		if (err == OP_OK_QUERY) {
			(void)modbus_data_model_write_coil(COIL_REG_BMS_IS_READABLE, 0);
			offline_log_transition(OFFLINE_LOG_CAT_BMS,
					       OFFLINE_LOG_LEVEL_INF,
					       &bms_online, true,
					       "BMS online", NULL);
			(void)modbus_data_model_write_input(INPUT_REG_BMS_BATTERY,
							  bms_read_results[READ_BATT_LEVEL]);
	LOG_DBG_RATELIMIT("BMS read success, Battery = %d",
			     bms_read_results[READ_BATT_LEVEL]);
		} else {
			(void)modbus_data_model_write_coil(COIL_REG_BMS_IS_READABLE, 1);
			offline_log_transition(OFFLINE_LOG_CAT_BMS,
					       OFFLINE_LOG_LEVEL_WRN,
					       &bms_online, false, NULL,
					       "BMS offline reason=modbus "
					       "query timeout");
			LOG_ERR("BMS modbus master read failed: %d", err);
		}

		if (discharge_count > 0U) {
			sum = 0U;
			for (uint8_t i = 0U; i < discharge_count; i++) {
				sum += discharge_samples[i];
			}
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_DISCHARGE_TIME,
				(uint16_t)(sum / discharge_count));
		} else {
			(void)modbus_data_model_write_input(INPUT_REG_BMS_REMAIN_DISCHARGE_TIME,
							  0xFFFFU);
		}
		memset(discharge_samples, 0, sizeof(discharge_samples));
		discharge_idx = 0U;
		discharge_count = 0U;

		if (charge_count > 0U) {
			sum = 0U;
			for (uint8_t i = 0U; i < charge_count; i++) {
				sum += charge_samples[i];
			}
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_CHARGE_TIME,
				(uint16_t)(sum / charge_count));
		} else {
			(void)modbus_data_model_write_input(INPUT_REG_BMS_REMAIN_CHARGE_TIME,
							  0xFFFFU);
		}
		memset(charge_samples, 0, sizeof(charge_samples));
		charge_idx = 0U;
		charge_count = 0U;
	}

	/* Total voltage / current every 7 s. */
	if (now - last_7s >= 7000U) {
		last_7s = now;

		ModbusQuery(&bms_mppt_master, bms_read_telegrams[READ_TOTAL_VOLTAGE]);
		if (osal_notify_wait(osal_notify_current(),
				     MODBUS_WAIT_TIMEOUT_MS) == OP_OK_QUERY) {
			(void)modbus_data_model_write_input(INPUT_REG_BMS_TOTAL_VOLTAGE,
							  bms_read_results[READ_TOTAL_VOLTAGE]);
	LOG_DBG_RATELIMIT("BMS total voltage = %d",
			     bms_read_results[READ_TOTAL_VOLTAGE]);
		} else {
			LOG_ERR("BMS total voltage read fail");
		}

		ModbusQuery(&bms_mppt_master, bms_read_telegrams[READ_TOTAL_CURRENT]);
		if (osal_notify_wait(osal_notify_current(),
				     MODBUS_WAIT_TIMEOUT_MS) == OP_OK_QUERY) {
			int16_t val = (int16_t)bms_read_results[READ_TOTAL_CURRENT];
			uint16_t abs_val = (uint16_t)abs(val);

			if (val <= 0) {
				(void)modbus_data_model_write_input(INPUT_REG_BMS_TOTAL_CURRENT,
								  (uint16_t)(-val));
				(void)modbus_data_model_write_coil(COIL_REG_BMS_IS_CHARGING, 0);
	LOG_DBG_RATELIMIT("BMS discharging, current = %d", abs_val);
			} else {
				(void)modbus_data_model_write_input(INPUT_REG_BMS_TOTAL_CURRENT,
								  (uint16_t)val);
				(void)modbus_data_model_write_coil(COIL_REG_BMS_IS_CHARGING, 1);
	LOG_DBG_RATELIMIT("BMS charging, current = %d", abs_val);
			}
		} else {
			LOG_ERR("BMS total current read fail");
		}
	}
}

static void car_bms_mppt_thread(void *a, void *b, void *c)
{
	static osal_notify_t bms_notify;

	(void)a; (void)b; (void)c;

	osal_notify_init(&bms_notify);
	osal_notify_register_current(&bms_notify);

	for (;;) {
		process_bms_logic();
		process_mppt_logic();
		k_msleep(100);
	}
}

K_THREAD_STACK_DEFINE(car_bms_mppt_stack, 4096);
static struct k_thread car_bms_mppt_thread_obj;

void car_bms_mppt_start(void)
{
	k_thread_create(&car_bms_mppt_thread_obj, car_bms_mppt_stack,
			K_THREAD_STACK_SIZEOF(car_bms_mppt_stack),
			car_bms_mppt_thread, NULL, NULL, NULL,
			OSAL_PRIO_NORMAL, 0, K_NO_WAIT);
	k_thread_name_set(&car_bms_mppt_thread_obj, "BmsReadTask");
}
