/*
 * printf_redirect.c - Zephyr port.
 *
 * With picolibc + CONFIG_STDOUT_CONSOLE, printf() is already routed to the
 * console UART (uart5) by Zephyr, so there is no need for a custom
 * _write() implementation. specify_redirect_uart() is kept for API
 * compatibility with the original code.
 */
#include "printf_redirect.h"

void specify_redirect_uart(const void *uart_dev)
{
	(void)uart_dev;
}
