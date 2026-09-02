/*
 * board.c - board init / application entry glue.
 */
#include "board.h"

#include <stdio.h>

#include "printf_redirect.h"
#include "car_task.h"
#include "uart_manage_port.h"
#include "system_def.h"

void board_gpio_init(void)
{
	/* Initial states copied from crane_ai_satefy_car.ioc:
	 * all power rails on: 3V3/5V/4G/bridge high, laser low (on),
	 * GPS_EN high, heart LED high.
	 */
	gpio_pin_configure_dt(&power_3v_gpio, GPIO_OUTPUT_ACTIVE);
	gpio_pin_configure_dt(&power_5v_gpio, GPIO_OUTPUT_ACTIVE);
	gpio_pin_configure_dt(&power_laser_gpio, GPIO_OUTPUT_ACTIVE);
	gpio_pin_configure_dt(&power_4g_gpio, GPIO_OUTPUT_ACTIVE);
	gpio_pin_configure_dt(&bridge_en_gpio, GPIO_OUTPUT_ACTIVE);
	gpio_pin_configure_dt(&gps_en_gpio, GPIO_OUTPUT_ACTIVE);
	gpio_pin_configure_dt(&heartbeat_led_gpio, GPIO_OUTPUT_ACTIVE);
}

void init_app(void)
{
	specify_redirect_uart(NULL);
	printf("\r\n[BOOT] craner_ai_safety_car (Zephyr)\r\n");
	printf("[INFO] [BOARD] fw time: %s %s\r\n", __DATE__, __TIME__);

	board_gpio_init();
	init_uart_manage();
	init_app_car_task();
}

