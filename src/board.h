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
static const struct gpio_dt_spec power_3v_gpio = GPIO_SPEC_ALIAS(power_3v);
static const struct gpio_dt_spec power_5v_gpio = GPIO_SPEC_ALIAS(power_5v);
static const struct gpio_dt_spec power_laser_gpio = GPIO_SPEC_ALIAS(power_laser);
static const struct gpio_dt_spec power_4g_gpio = GPIO_SPEC_ALIAS(power_4g);
static const struct gpio_dt_spec bridge_en_gpio = GPIO_SPEC_ALIAS(net_bridge_en);
static const struct gpio_dt_spec gps_en_gpio = GPIO_SPEC_ALIAS(gps_en);

/* Logical helpers: "on" always means active for the rail. */
#define GPIO_WRITE(spec, on) gpio_pin_set_dt(&(spec), (on) ? 1 : 0)
#define GPIO_READ(spec) gpio_pin_get_dt(&(spec))

void board_gpio_init(void);
void init_app(void);

#ifdef __cplusplus
}
#endif

#endif /* BOARD_H */

