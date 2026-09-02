/*
 * main.c - Zephyr application entry point.
 */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>

#include <stdio.h>

#include "board.h"
#include "osal_zephyr.h"

/*
 * IWDG feed thread. The old firmware only fed the watchdog from the web/OTA
 * task; with Zephyr the IWDG is enabled from the device tree and a dedicated
 * low priority thread feeds it every 5 s.
 */
static void watchdog_feed_thread(void *a, void *b, void *c)
{
	const struct device *wdt = DEVICE_DT_GET(DT_ALIAS(watchdog0));
	struct wdt_timeout_cfg cfg = {0};
	int wdt_id;

	(void)a; (void)b; (void)c;

	if (!device_is_ready(wdt)) {
		printf("[WDT][E] watchdog device not ready\r\n");
		return;
	}

	cfg.window.min = 0U;
	cfg.window.max = 10000U;
	cfg.callback = NULL;
	cfg.flags = WDT_FLAG_RESET_SOC;

	wdt_id = wdt_install_timeout(wdt, &cfg);
	if (wdt_id < 0) {
		printf("[WDT][E] wdt_install_timeout failed: %d\r\n", wdt_id);
		return;
	}

	if (wdt_setup(wdt, 0) != 0) {
		printf("[WDT][E] wdt_setup failed\r\n");
		return;
	}

	printf("[WDT][I] IWDG armed, feeding every 5 s\r\n");
	for (;;) {
		(void)wdt_feed(wdt, wdt_id);
		k_msleep(5000);
	}
}

K_THREAD_STACK_DEFINE(watchdog_feed_stack, 1024);
static struct k_thread watchdog_feed_thread_obj;

int main(void)
{
	init_app();

	k_thread_create(&watchdog_feed_thread_obj, watchdog_feed_stack,
			K_THREAD_STACK_SIZEOF(watchdog_feed_stack),
			watchdog_feed_thread, NULL, NULL, NULL,
			OSAL_PRIO_LOW, 0, K_NO_WAIT);
	k_thread_name_set(&watchdog_feed_thread_obj, "WdtFeed");

	return 0;
}

