/*
 * uart_manage_port.c - Zephyr UART table for the car.
 *
 *   "laser_01" -> usart6 (PC6/PC7, 115200)
 *   "laser_02" -> usart2 (PD5/PD6, 115200)
 *   "gps"      -> usart3 (PD8/PD9, 115200)
 */
#include "uart_manage_port.h"

#include "uart_manage.h"
#include "system_def.h"

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_uart, CONFIG_LOG_DEFAULT_LEVEL);


#if defined(__GNUC__)
#define DMA_BUFFER __attribute__((aligned(32)))
#else
#define DMA_BUFFER
#endif

static uint8_t usart6_recv_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart6_send_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart6_send_fifo_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart6_process_buff[1024U] DMA_BUFFER __dtcm_noinit_section;

static uint8_t usart2_recv_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart2_send_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart2_send_fifo_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart2_process_buff[1024U] DMA_BUFFER __dtcm_noinit_section;

static uint8_t usart3_recv_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart3_send_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart3_send_fifo_buff[256U] DMA_BUFFER __dtcm_noinit_section;
static uint8_t usart3_process_buff[1024U] DMA_BUFFER __dtcm_noinit_section;

static const uart_inferface_t uart_manage_table[] = {
	{
		.name = "laser_01",
		.uart_dev = DEVICE_DT_GET(DT_NODELABEL(usart6)),
		.baudrate = 115200U,
		.recv_buffer = usart6_recv_buff,
		.recv_buffer_size = sizeof(usart6_recv_buff),
		.process_buffer = usart6_process_buff,
		.process_buffer_size = sizeof(usart6_process_buff),
		.recv_callback = NULL,
		.send_buffer = usart6_send_buff,
		.send_buffer_size = sizeof(usart6_send_buff),
		.send_fifo_buffer = usart6_send_fifo_buff,
		.send_fifo_size = sizeof(usart6_send_fifo_buff),
		.send_callback = NULL,
	},
	{
		.name = "laser_02",
		.uart_dev = DEVICE_DT_GET(DT_NODELABEL(usart2)),
		.baudrate = 115200U,
		.recv_buffer = usart2_recv_buff,
		.recv_buffer_size = sizeof(usart2_recv_buff),
		.process_buffer = usart2_process_buff,
		.process_buffer_size = sizeof(usart2_process_buff),
		.recv_callback = NULL,
		.send_buffer = usart2_send_buff,
		.send_buffer_size = sizeof(usart2_send_buff),
		.send_fifo_buffer = usart2_send_fifo_buff,
		.send_fifo_size = sizeof(usart2_send_fifo_buff),
		.send_callback = NULL,
	},
	{
		.name = "gps",
		.uart_dev = DEVICE_DT_GET(DT_NODELABEL(usart3)),
		.baudrate = 115200U,
		.recv_buffer = usart3_recv_buff,
		.recv_buffer_size = sizeof(usart3_recv_buff),
		.process_buffer = usart3_process_buff,
		.process_buffer_size = sizeof(usart3_process_buff),
		.recv_callback = NULL,
		.send_buffer = usart3_send_buff,
		.send_buffer_size = sizeof(usart3_send_buff),
		.send_fifo_buffer = usart3_send_fifo_buff,
		.send_fifo_size = sizeof(usart3_send_fifo_buff),
		.send_callback = NULL,
	},
};

void init_uart_manage(void)
{
	const uint16_t table_size =
		(uint16_t)(sizeof(uart_manage_table) / sizeof(uart_manage_table[0]));

	for (uint16_t i = 0U; i < table_size; ++i) {
		int ret = uart_manage_register_interface(
			(uart_inferface_t *)&uart_manage_table[i]);
		if (ret != UART_MANAGE_OK) {
			LOG_ERR("uart_manage register %s failed: %d",
			     uart_manage_table[i].name, ret);
			continue;
		}

		ret = uart_manage_enable_recv(uart_manage_table[i].uart_dev);
		if (ret != UART_MANAGE_OK) {
			LOG_ERR("uart_manage enable %s failed: %d",
			     uart_manage_table[i].name, ret);
			continue;
		}

		LOG_INF("uart_manage init %s ok", uart_manage_table[i].name);
	}
}
