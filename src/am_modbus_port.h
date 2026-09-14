/*
 * am_modbus_port.h - Zephyr port configuration for the am_modbus library.
 *
 * The original library was written against FreeRTOS + STM32 HAL UART.
 * This port maps:
 *   - RTOS primitives  -> Zephyr kernel objects (k_sem, k_timer, k_thread,
 *                         plus osal_notify_t for task notifications)
 *   - HAL UART         -> Zephyr UART driver (interrupt driven)
 *   - HAL GPIO         -> Zephyr gpio_dt_spec (optional RS-485 direction pin)
 */
#ifndef THIRD_PARTY_MODBUS_LIB_CONFIG_MODBUSCONFIG_H_
#define THIRD_PARTY_MODBUS_LIB_CONFIG_MODBUSCONFIG_H_

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/gpio.h>
#include <stdint.h>
#include <stdbool.h>

#include "osal_zephyr.h"

/* Uncomment the following line to enable support for Modbus RTU over USB CDC profile. */
//#define ENABLE_USB_CDC 1

/* Uncomment the following line to enable support for Modbus TCP. */
//#define ENABLE_TCP 1

/* The original DMA receive-to-idle mode is replaced by interrupt driven RX. */
//#define ENABLE_USART_DMA 1

#define T35             5   /* T3.5 end-of-frame detection window (ms) */
#define MAX_BUFFER  256     /* Maximum size for the communication buffer in bytes. */
#define TIMEOUT_MODBUS 1000 /* Timeout for master query (ms) */
/*
 * Only the BMS/MPPT RTU master is instantiated in this product
 * (one 4 KB task stack each). Keep one spare handler for future use;
 * 4 reserved stacks wasted ~8 KB of RAM.
 */
#define MAX_M_HANDLERS 2
#define MAX_TELEGRAMS 6     /* Max number of Telegrams in master queue */

#if ENABLE_TCP == 1
#define NUMBERTCPCONN   4
#define TCPAGINGCYCLES  1000
#endif

/*
 * UART abstraction used by the Modbus library.
 * The application fills one instance per physical UART and passes it to
 * init_modbus_master() / init_modbus_slave().
 */
typedef struct
{
    const struct device *dev;      /* Zephyr UART device */
    uint32_t baudrate;             /* e.g. 9600 */
    const struct gpio_dt_spec *en_gpio; /* optional RS-485 direction pin (NULL = none) */
    uint8_t dataRX;                /* scratch byte (kept for API compatibility) */
    volatile uint8_t tx_busy;      /* TX busy flag */
} modbus_uart_t;

#endif /* THIRD_PARTY_MODBUS_LIB_CONFIG_MODBUSCONFIG_H_ */
