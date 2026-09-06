/*
 * main.c - Zephyr application entry point.
 */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>

#include <stdio.h>

#include "board.h"
#include "osal_zephyr.h"
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_main, CONFIG_LOG_DEFAULT_LEVEL);


#if !defined(CONFIG_SYS_HEALTH_WATCHDOG_FEED_BACKEND)
/*
 * Legacy IWDG feed thread. When the system health watchdog feed backend is
 * enabled the backend owns the watchdog so that it can stop feeding on a
 * health action (network watchdog); this thread is compiled out to avoid two
 * owners installing channels on the same IWDG.
 */
static void watchdog_feed_thread(void *a, void *b, void *c)
{
	const struct device *wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
	struct wdt_timeout_cfg cfg = {0};
	int wdt_id;

	(void)a; (void)b; (void)c;

	if (!device_is_ready(wdt)) {
		LOG_ERR("watchdog device not ready");
		return;
	}

	cfg.window.min = 0U;
	cfg.window.max = 10000U;
	cfg.callback = NULL;
	cfg.flags = WDT_FLAG_RESET_SOC;

	wdt_id = wdt_install_timeout(wdt, &cfg);
	if (wdt_id < 0) {
		LOG_ERR("wdt_install_timeout failed: %d", wdt_id);
		return;
	}

	if (wdt_setup(wdt, 0) != 0) {
		LOG_ERR("wdt_setup failed");
		return;
	}

	LOG_INF("IWDG armed, feeding every 5 s");
	for (;;) {
		(void)wdt_feed(wdt, wdt_id);
		k_msleep(5000);
	}
}

K_THREAD_STACK_DEFINE(watchdog_feed_stack, 1024);
static struct k_thread watchdog_feed_thread_obj;
#endif

int main(void)
{
	init_app();

#if !defined(CONFIG_SYS_HEALTH_WATCHDOG_FEED_BACKEND)
	k_thread_create(&watchdog_feed_thread_obj, watchdog_feed_stack,
			K_THREAD_STACK_SIZEOF(watchdog_feed_stack),
			watchdog_feed_thread, NULL, NULL, NULL,
			OSAL_PRIO_LOW, 0, K_NO_WAIT);
	k_thread_name_set(&watchdog_feed_thread_obj, "WdtFeed");
#endif

	return 0;
}

