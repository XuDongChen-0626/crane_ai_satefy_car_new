/*
 * car_bms_mppt.c - BMS + MPPT polling thread (Zephyr Modbus RTU client).
 * Ported from app_bms.c + app_mppt.c of the CubeMX firmware.
 */
#include "car_bms_mppt.h"

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>

#include "modbus_data_model.h"
#include "system_def.h"
#include "modbus_rtu_master.h"
#include "car_health.h"
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_bms_mppt, CONFIG_LOG_DEFAULT_LEVEL);

typedef enum {
	MPPT_CHARGE_STATUS_NOT_CHARGING = 0,
	MPPT_CHARGE_STATUS_CHARGING = 1,
	MPPT_CHARGE_STATUS_ERROR = 2,
	MPPT_CHARGE_STATUS_NA = 3
} MpptChargeStatus_t;

static uint16_t discharge_samples[BMS_SAMPLE_BUFFER_SIZE] __dtcm_noinit_section;
static uint16_t charge_samples[BMS_SAMPLE_BUFFER_SIZE] __dtcm_noinit_section;
static uint8_t discharge_idx;
static uint8_t discharge_count;
static uint8_t charge_idx;
static uint8_t charge_count;
static bool discharge_period_valid;
static bool charge_period_valid;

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
		uint16_t raw_status;
		int err;

		last_8s = now;

		err = mppt_modbus_read_input_reg(REG_MPPT_DEVICE_STATUS,
						 &raw_status);
		if (err == 0) {
			MpptChargeStatus_t status;

			sys_health_event_report(CAR_HEALTH_EVENT_MPPT);

			status = parse_mppt_charge_status(raw_status);
			(void)modbus_data_model_write_input(INPUT_REG_MPPT_CHARGE_STATUS,
							  (uint16_t)status);
			LOG_DBG_RATELIMIT("MPPT Charge Status = %d (Raw Reg: %04X)",
					     (int)status, raw_status);
		} else {
			LOG_WRN_RATELIMIT("MPPT Charge Status read fail: %d", err);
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
	bool bms_read_ok = false;

	if (is_power_sleep_flag == 1U) {
		return;
	}

	/* Sample discharge / charge remaining time every 500 ms. */
	if (now - last_500ms >= 500U) {
		uint16_t val;

		last_500ms = now;

		err1 = bms_modbus_read_holding_reg(REG_REMAIN_DISCHARGE, &val);
		if (err1 == 0) {
			bms_read_ok = true;
			discharge_period_valid = true;
			if (val != 0xFFFFU) {
				discharge_samples[discharge_idx % BMS_SAMPLE_VALID_COUNT] = val;
				discharge_idx++;
				if (discharge_count < BMS_SAMPLE_VALID_COUNT) {
					discharge_count++;
				}
			}
		} else {
			LOG_WRN_RATELIMIT("READ_REMAIN_DISCHARGE read fail: %d",
					  err1);
		}

		err2 = bms_modbus_read_holding_reg(REG_REMAIN_CHARGE, &val);
		if (err2 == 0) {
			bms_read_ok = true;
			charge_period_valid = true;
			if (val != 0xFFFFU) {
				charge_samples[charge_idx % BMS_SAMPLE_VALID_COUNT] = val;
				charge_idx++;
				if (charge_count < BMS_SAMPLE_VALID_COUNT) {
					charge_count++;
				}
			}
		} else {
			LOG_WRN_RATELIMIT("BMS charge time read fail: %d",
					  err2);
		}
	}

	/* Battery level + average remaining times every 11 s. */
	if (now - last_11s >= 11000U) {
		uint32_t sum;
		uint16_t batt_level;

		last_11s = now;

		err = bms_modbus_read_holding_reg(REG_BATTERY_LEVEL,
						  &batt_level);
		if (err == 0) {
			bms_read_ok = true;
			(void)modbus_data_model_write_input(INPUT_REG_BMS_BATTERY,
							  batt_level);
			LOG_DBG_RATELIMIT("BMS read success, Battery = %d",
					  batt_level);
		} else {
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_BATTERY,
				BMS_INPUT_OFFLINE_SENTINEL);
			LOG_WRN_RATELIMIT("BMS modbus master read failed: %d",
					  err);
		}

		if (discharge_count > 0U) {
			sum = 0U;
			for (uint8_t i = 0U; i < discharge_count; i++) {
				sum += discharge_samples[i];
			}
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_DISCHARGE_TIME,
				(uint16_t)(sum / discharge_count));
		} else if (discharge_period_valid) {
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_DISCHARGE_TIME,
				BMS_INPUT_OFFLINE_SENTINEL);
		}
		memset(discharge_samples, 0, sizeof(discharge_samples));
		discharge_idx = 0U;
		discharge_count = 0U;
		discharge_period_valid = false;

		if (charge_count > 0U) {
			sum = 0U;
			for (uint8_t i = 0U; i < charge_count; i++) {
				sum += charge_samples[i];
			}
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_CHARGE_TIME,
				(uint16_t)(sum / charge_count));
		} else if (charge_period_valid) {
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_CHARGE_TIME,
				BMS_INPUT_OFFLINE_SENTINEL);
		}
		memset(charge_samples, 0, sizeof(charge_samples));
		charge_idx = 0U;
		charge_count = 0U;
		charge_period_valid = false;
	}

	/* Total voltage / current every 7 s. */
	if (now - last_7s >= 7000U) {
		uint16_t total_voltage;
		uint16_t total_current;

		last_7s = now;

		err = bms_modbus_read_holding_reg(REG_TOTAL_VOLTAGE,
						  &total_voltage);
		if (err == 0) {
			bms_read_ok = true;
			(void)modbus_data_model_write_input(INPUT_REG_BMS_TOTAL_VOLTAGE,
							  total_voltage);
			LOG_DBG_RATELIMIT("BMS total voltage = %d",
					  total_voltage);
		} else {
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_TOTAL_VOLTAGE,
				BMS_INPUT_OFFLINE_SENTINEL);
			LOG_WRN_RATELIMIT("BMS total voltage read fail: %d", err);
		}

		err = bms_modbus_read_holding_reg(REG_TOTAL_CURRENT,
						  &total_current);
		if (err == 0) {
			int16_t val = (int16_t)total_current;
			uint16_t abs_val = (uint16_t)abs(val);

			bms_read_ok = true;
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
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_TOTAL_CURRENT,
				BMS_INPUT_OFFLINE_SENTINEL);
			(void)modbus_data_model_write_coil(
				COIL_REG_BMS_IS_CHARGING, 0);
			LOG_WRN_RATELIMIT("BMS total current read fail: %d", err);
		}
	}

	if (bms_read_ok) {
		sys_health_event_report(CAR_HEALTH_EVENT_BMS);
	}
}

static void car_bms_mppt_thread(void *a, void *b, void *c)
{
	(void)a; (void)b; (void)c;

	for (;;) {
		process_bms_logic();
		/* MPPT 对前序 BMS 报文后的总线恢复时间要求较长，需要添加100ms等待总线恢复，
		不然会出现 MPPT 读取失败的情况 */
		k_msleep(100);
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
			K_PRIO_PREEMPT(3), 0, K_NO_WAIT);
	k_thread_name_set(&car_bms_mppt_thread_obj, "BmsMpptReadTask");
}
