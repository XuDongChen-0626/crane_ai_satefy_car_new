/*
 * car_laser.c - SFA1000A laser rangefinder polling (uart6 / usart2).
 * Ported from app_laser.c of the CubeMX firmware.
 */
#include "car_laser.h"

#include <stdbool.h>
#include <string.h>

#include <zephyr/kernel.h>

#include "uart_manage.h"
#include "osal_zephyr.h"
#include "modbus_data_model.h"
#include "system_def.h"
#include "offline_log_service.h"
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_laser, CONFIG_LOG_DEFAULT_LEVEL);


static uint32_t laser_offline_cnt_01;
static uint32_t laser_offline_cnt_02;
static bool laser_online_01;
static bool laser_online_02;

static const uint8_t laser_single_cmd[8] = {
	0x55, 0xAA, 0x88, 0xFF, 0xFF, 0xFF, 0xFF, 0x84
};

static void process_single_laser(const char *uart_name,
				 uint16_t input_reg_add,
				 uint16_t err_reg_add,
				 uint32_t *offline_cnt,
				 bool *online_state)
{
	uart_inferface_t *m_obj = uart_manage_get_obj_by_name(uart_name);
	lwrb_sz_t available;
	bool frame_found = false;

	if (m_obj == NULL) {
		return;
	}

	available = lwrb_get_full(&m_obj->process_ring_buffer);
	while (available >= 8U && !frame_found) {
		uint8_t buf[8];

		lwrb_peek(&m_obj->process_ring_buffer, 0, buf, 3);
		if (buf[0] == 0x55U && buf[1] == 0xAAU && buf[2] == 0x88U) {
			uint8_t checksum;

			lwrb_read(&m_obj->process_ring_buffer, buf, 8);
			checksum = (uint8_t)(buf[0] + buf[1] + buf[2] + buf[3] +
					     buf[4] + buf[5] + buf[6]);
			if (checksum == buf[7]) {
				uint8_t status = buf[3];

				*offline_cnt = 0U;
				(void)modbus_data_model_write_coil(err_reg_add, 0);
				if (!*online_state) {
					*online_state = true;
					(void)offline_log_event(
						OFFLINE_LOG_CAT_LASER,
						OFFLINE_LOG_LEVEL_INF,
						"%s online", uart_name);
				}
				if (status == 1U) {
					uint16_t distance =
						(uint16_t)((buf[5] << 8) | buf[6]);
	LOG_DBG_RATELIMIT("[%s] Range Success: %d m",
					     uart_name, distance);
					(void)modbus_data_model_write_input(input_reg_add,
									  distance);
				} else {
					LOG_ERR("[%s] Measure Failed, write 0m",
					     uart_name);
					(void)modbus_data_model_write_input(input_reg_add, 0);
				}
				frame_found = true;
			} else {
				LOG_ERR("[%s] Checksum Error! Calc:0x%02X, Recv:0x%02X",
				     uart_name, checksum, buf[7]);
			}
			available = lwrb_get_full(&m_obj->process_ring_buffer);
		} else {
			lwrb_read(&m_obj->process_ring_buffer, buf, 1);
			available--;
		}
	}

	if (frame_found) {
		lwrb_reset(&m_obj->process_ring_buffer);
	} else {
		(*offline_cnt)++;
		if (*offline_cnt > 3U) {
			(void)modbus_data_model_write_coil(err_reg_add, 1);
			(void)modbus_data_model_write_input(input_reg_add, 0);
			if (*online_state) {
				*online_state = false;
				(void)offline_log_event(
					OFFLINE_LOG_CAT_LASER,
					OFFLINE_LOG_LEVEL_WRN,
					"%s offline reason=no valid frame "
					"for %u consecutive polls",
					uart_name, *offline_cnt);
			}
			LOG_ERR("[%s] Offline! Data cannot be read", uart_name);
		}
	}
}

static void process_laser_logic(void)
{
	if (is_power_sleep_flag == 1U) {
		return;
	}

	(void)uart_manage_send_by_name("laser_01",
				       (uint8_t *)laser_single_cmd,
				       sizeof(laser_single_cmd));
	(void)uart_manage_send_by_name("laser_02",
				       (uint8_t *)laser_single_cmd,
				       sizeof(laser_single_cmd));

	process_single_laser("laser_01", INPUT_REG_LASER_01_DISTANCE,
			     COIL_REG_LASER_01_IS_READABLE,
			     &laser_offline_cnt_01, &laser_online_01);
	process_single_laser("laser_02", INPUT_REG_LASER_02_DISTANCE,
			     COIL_REG_LASER_02_IS_READABLE,
			     &laser_offline_cnt_02, &laser_online_02);
}

static void car_laser_thread(void *a, void *b, void *c)
{
	(void)a; (void)b; (void)c;

	for (;;) {
		process_laser_logic();
		k_msleep(1000);
	}
}

K_THREAD_STACK_DEFINE(car_laser_stack, 4096);
static struct k_thread car_laser_thread_obj;

void car_laser_start(void)
{
	k_thread_create(&car_laser_thread_obj, car_laser_stack,
			K_THREAD_STACK_SIZEOF(car_laser_stack),
			car_laser_thread, NULL, NULL, NULL,
			OSAL_PRIO_NORMAL, 0, K_NO_WAIT);
	k_thread_name_set(&car_laser_thread_obj, "LaserTask");
}
