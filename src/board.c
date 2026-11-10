/*
 * board.c - board init / application entry glue.
 */
#include "board.h"

#include "car_task.h"
#include "system_def.h"

#include <errno.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_board, CONFIG_LOG_DEFAULT_LEVEL);


void board_gpio_init(void)
{
	/* V3 main board: the 3V3/5V rail switches are gone, only the rails the
	 * car module controls are left. Enable the rails used by this product;
	 * the bridge rail exists only on the flat-top version.
	 */
	gpio_pin_configure_dt(&laser_en_gpio, GPIO_OUTPUT_ACTIVE);
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	gpio_pin_configure_dt(&bridge_ct_gpio, GPIO_OUTPUT_ACTIVE);
#else
	/* The luffing-jib version has no bridge rail. */
	gpio_pin_configure_dt(&bridge_ct_gpio, GPIO_OUTPUT_INACTIVE);
#endif
	gpio_pin_configure_dt(&cctv_ct_gpio, GPIO_OUTPUT_ACTIVE);
	gpio_pin_configure_dt(&heartbeat_led_gpio, GPIO_OUTPUT_ACTIVE);

	/* RS485 direction pins start in receive mode (low) so neither bus is
	 * driven before its Modbus stack takes the pin over. */
	gpio_pin_configure_dt(&imu_rs485_re_gpio, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&bms_rs485_re_gpio, GPIO_OUTPUT_INACTIVE);
}

/*
 * The Ethernet PHY is probed during device init (phy_mii_init() reads the PHY
 * ID at POST_KERNEL priority 60, before main() runs), so ETH_EN has to be
 * asserted earlier. The STM32 GPIO ports are created at PRE_KERNEL_1, which
 * makes POST_KERNEL 45 the slot between the GPIO drivers and the PHY.
 *
 * The external 12V supply (PF3_BMQ_EN, feeds IMU/BMS/MPPT/camera) and the
 * isolated RS485 supply are enabled here as well, so the field devices get the
 * longest possible power-on time before the Modbus stacks start polling.
 */
static int board_early_power_init(void)
{
	if (!gpio_is_ready_dt(&eth_en_gpio) ||
	    !gpio_is_ready_dt(&rs485_en_gpio) ||
	    !gpio_is_ready_dt(&ext_12v_en_gpio)) {
		LOG_ERR("early power enable: GPIO not ready");
		return -ENODEV;
	}

	(void)gpio_pin_configure_dt(&eth_en_gpio, GPIO_OUTPUT_ACTIVE);
	(void)gpio_pin_configure_dt(&rs485_en_gpio, GPIO_OUTPUT_ACTIVE);
	/* PF3_BMQ_EN is active high: drive it high to power the external 12V
	 * devices (IMU, BMS/MPPT, camera) at boot. */
	(void)gpio_pin_configure_dt(&ext_12v_en_gpio, GPIO_OUTPUT_ACTIVE);

	return 0;
}

SYS_INIT(board_early_power_init, POST_KERNEL, 45);

void init_app(void)
{
	LOG_INF("[BOOT] craner_ai_safety_car (Zephyr)");
	LOG_INF("fw time: %s %s", __DATE__, __TIME__);

	board_gpio_init();
	init_app_car_task();
}
