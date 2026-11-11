/*
 * board.h - board GPIO aliases and helpers (DTS driven).
 */
#ifndef BOARD_H
#define BOARD_H

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GPIO_SPEC_ALIAS(alias) GPIO_DT_SPEC_GET(DT_ALIAS(alias), gpios)

static const struct gpio_dt_spec heartbeat_led_gpio = GPIO_SPEC_ALIAS(heartbeat_led);
/* V3 main board: 3V3/5V rails are gone; these are the rails the car controls. */
static const struct gpio_dt_spec laser_en_gpio = GPIO_SPEC_ALIAS(laser_en);
/* 12V_WQ: flat-top bridge; luffing-jib always-on Ethernet switch supply. */
static const struct gpio_dt_spec bridge_ct_gpio = GPIO_SPEC_ALIAS(bridge_ct);
static const struct gpio_dt_spec cctv_ct_gpio = GPIO_SPEC_ALIAS(cctv_ct);
/* Supplies that must be on before their driver/user starts (see board.c). */
static const struct gpio_dt_spec rs485_en_gpio = GPIO_SPEC_ALIAS(rs485_en);
static const struct gpio_dt_spec eth_en_gpio = GPIO_SPEC_ALIAS(eth_en);
/* PF3_BMQ_EN: master enable of the external 12V supply (IMU, BMS/MPPT, ...). */
static const struct gpio_dt_spec ext_12v_en_gpio = GPIO_SPEC_ALIAS(ext_12v_en);
/* RS485 nRE+DE direction pins (high = transmit); idle state = receive. */
static const struct gpio_dt_spec imu_rs485_re_gpio = GPIO_SPEC_ALIAS(imu_rs485_re);
static const struct gpio_dt_spec bms_rs485_re_gpio = GPIO_SPEC_ALIAS(bms_rs485_re);

/* Logical helpers: "on" always means active for the rail. */
#define GPIO_WRITE(spec, on) gpio_pin_set_dt(&(spec), (on) ? 1 : 0)
#define GPIO_READ(spec) gpio_pin_get_dt(&(spec))

void board_gpio_init(void);
void init_app(void);

#ifdef __cplusplus
}
#endif

#endif /* BOARD_H */
