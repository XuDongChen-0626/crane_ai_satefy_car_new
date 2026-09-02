/*
 * printf_redirect.h - Zephyr port.
 */
#ifndef PRINTF_REDIRECT_H
#define PRINTF_REDIRECT_H

#ifdef __cplusplus
extern "C" {
#endif

void specify_redirect_uart(const void *uart_dev);

#ifdef __cplusplus
}
#endif

#endif /* PRINTF_REDIRECT_H */
