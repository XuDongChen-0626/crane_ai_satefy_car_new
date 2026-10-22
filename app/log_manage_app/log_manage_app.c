/*
 * Application log management.
 *
 * Enabling a log backend resets every source filter to the backend default,
 * so a single SYS_INIT-time filter is not reliable while shell backends are
 * starting. Apply the initial product policy after that window.
 */

#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(log_manage_app, CONFIG_LOG_DEFAULT_LEVEL);

#define FILTER_START_DELAY_MS 1500U
#define FILTER_RETRY_PERIOD_MS 1000U
#define FILTER_RETRY_COUNT 5U

struct runtime_log_filter {
	const char *source_name;
	uint32_t level;
};

static const struct runtime_log_filter filters[] = {
	{ "modbus", LOG_LEVEL_ERR },
};

static void apply_filters(void)
{
	for (size_t i = 0U; i < ARRAY_SIZE(filters); i++) {
		int16_t source_id = log_source_id_get(filters[i].source_name);

		if (source_id >= 0) {
			(void)log_filter_set(NULL, Z_LOG_LOCAL_DOMAIN_ID,
					     source_id, filters[i].level);
		}
	}
}

static void log_manage_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	k_sleep(K_MSEC(FILTER_START_DELAY_MS));
	for (uint32_t i = 0U; i < FILTER_RETRY_COUNT; i++) {
		apply_filters();
		k_sleep(K_MSEC(FILTER_RETRY_PERIOD_MS));
	}
}

K_THREAD_DEFINE(log_manage_app_tid, 768,
		log_manage_thread, NULL, NULL, NULL, 10, 0, 0);
