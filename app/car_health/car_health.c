/*
 * car_health.c - product health event table and OTA/sleep gating.
 *
 * Detection model: business threads report "I am alive" after every
 * successful read/probe. The system_health_service marks an event offline
 * when no report arrives within its offline_timeout_ms, then fires
 * offline_first/online_first callbacks exactly once per transition. Those
 * callbacks are the single writer of online/offline offline-log events.
 *
 * The network probe event doubles as the "network watchdog": on sustained
 * ICMP failure the health state machine requests STOP_WATCHDOG_FEED, the
 * watchdog backend stops feeding the IWDG, and the SoC resets.
 */

#include "car_health.h"

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "system_health_service.h"
#include "offline_log_service.h"

#if defined(CONFIG_TIME_MANAGER_SERVICE)
#include "time_manager_service.h"
#endif
#if defined(CONFIG_MCUMGR_GRP_IMG)
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt_callbacks.h>
#endif

LOG_MODULE_REGISTER(car_health, CONFIG_LOG_DEFAULT_LEVEL);

struct health_log_map {
	uint16_t event;
	enum offline_log_category cat;
	const char *label;
};

static const struct health_log_map log_map[] = {
#if defined(CONFIG_OFFLINE_LOG_SERVICE)
	{ CAR_HEALTH_EVENT_BMS,    OFFLINE_LOG_CAT_BMS,    "BMS" },
	{ CAR_HEALTH_EVENT_MPPT,   OFFLINE_LOG_CAT_MPPT,   "MPPT" },
	{ CAR_HEALTH_EVENT_LASER1, OFFLINE_LOG_CAT_LASER,  "laser_01" },
	{ CAR_HEALTH_EVENT_LASER2, OFFLINE_LOG_CAT_LASER,  "laser_02" },
	{ CAR_HEALTH_EVENT_CCTV,   OFFLINE_LOG_CAT_NETWORK, "CCTV" },
	{ CAR_HEALTH_EVENT_BRIDGE, OFFLINE_LOG_CAT_NETWORK, "bridge" },
#endif
};

static void health_offline_first(const struct sys_health_event_status *st)
{
	LOG_WRN("health event %s offline", st->name);
#if defined(CONFIG_OFFLINE_LOG_SERVICE)
	for (size_t i = 0; i < ARRAY_SIZE(log_map); i++) {
		if (log_map[i].event == st->event) {
			(void)offline_log_event(
				log_map[i].cat, OFFLINE_LOG_LEVEL_WRN,
				"%s offline (no report within %u ms)",
				log_map[i].label, st->offline_timeout_ms);
			return;
		}
	}
#endif
}

static void health_online_first(const struct sys_health_event_status *st)
{
	LOG_INF("health event %s online", st->name);
#if defined(CONFIG_OFFLINE_LOG_SERVICE)
	for (size_t i = 0; i < ARRAY_SIZE(log_map); i++) {
		if (log_map[i].event == st->event) {
			(void)offline_log_event(
				log_map[i].cat, OFFLINE_LOG_LEVEL_INF,
				"%s online", log_map[i].label);
			return;
		}
	}
#endif
}

static uint32_t net_probe_offline_timeout_ms(void)
{
	uint64_t t = (uint64_t)CONFIG_SYS_HEALTH_ICMP_PROBE_PERIOD_MS *
		     CONFIG_SYS_HEALTH_ICMP_PROBE_MAX_CONSECUTIVE_FAILURES;

	t += CONFIG_SYS_HEALTH_ICMP_PROBE_TIMEOUT_MS;
	return (uint32_t)MIN(t, UINT32_MAX);
}

#if defined(CONFIG_TIME_MANAGER_SERVICE)
static int health_time_get_unix_s(int64_t *unix_time_s, void *user_data)
{
	int64_t utc_ms;
	int ret;

	ARG_UNUSED(user_data);
	if (unix_time_s == NULL) {
		return -EINVAL;
	}
	ret = time_manager_get_utc_ms(&utc_ms);
	if (ret != 0) {
		return ret;
	}
	*unix_time_s = utc_ms / MSEC_PER_SEC;
	return 0;
}
#endif

static const struct sys_health_event health_events[] = {
	{
		.event = CAR_HEALTH_EVENT_NET_PROBE,
		.name = "net_probe",
		.enable = IS_ENABLED(CONFIG_SYS_HEALTH_ICMP_PROBE),
		.priority = 2U,
		.offline_timeout_ms =
			(CONFIG_SYS_HEALTH_ICMP_PROBE_PERIOD_MS *
			 CONFIG_SYS_HEALTH_ICMP_PROBE_MAX_CONSECUTIVE_FAILURES) +
			CONFIG_SYS_HEALTH_ICMP_PROBE_TIMEOUT_MS,
		.action_mask = SYS_HEALTH_ACTION_LOG |
			       SYS_HEALTH_ACTION_SET_DEGRADED |
			       SYS_HEALTH_ACTION_STOP_WATCHDOG_FEED,
		.action_delay_ms = 0U,
	},
	{
		.event = CAR_HEALTH_EVENT_BMS,
		.name = "bms",
		.enable = IS_ENABLED(CONFIG_CAR_ENABLE_BMS_MPPT),
		.priority = 3U,
		.offline_timeout_ms = 30000U,
		.action_mask = SYS_HEALTH_ACTION_LOG,
		.offline_first_func = health_offline_first,
		.online_first_func = health_online_first,
	},
	{
		.event = CAR_HEALTH_EVENT_MPPT,
		.name = "mppt",
		.enable = IS_ENABLED(CONFIG_CAR_ENABLE_BMS_MPPT),
		.priority = 3U,
		.offline_timeout_ms = 25000U,
		.action_mask = SYS_HEALTH_ACTION_LOG,
		.offline_first_func = health_offline_first,
		.online_first_func = health_online_first,
	},
	{
		.event = CAR_HEALTH_EVENT_LASER1,
		.name = "laser_01",
		.enable = true,
		.priority = 4U,
		.offline_timeout_ms = 5000U,
		.action_mask = SYS_HEALTH_ACTION_LOG,
		.offline_first_func = health_offline_first,
		.online_first_func = health_online_first,
	},
	{
		.event = CAR_HEALTH_EVENT_LASER2,
		.name = "laser_02",
		.enable = true,
		.priority = 4U,
		.offline_timeout_ms = 5000U,
		.action_mask = SYS_HEALTH_ACTION_LOG,
		.offline_first_func = health_offline_first,
		.online_first_func = health_online_first,
	},
	{
		.event = CAR_HEALTH_EVENT_CCTV,
		.name = "cctv",
		.enable = true,
		.priority = 4U,
		.offline_timeout_ms = 6000U,
		.action_mask = SYS_HEALTH_ACTION_LOG,
		.offline_first_func = health_offline_first,
		.online_first_func = health_online_first,
	},
	{
		.event = CAR_HEALTH_EVENT_BRIDGE,
		.name = "bridge",
		.enable = IS_ENABLED(CONFIG_CAR_CRANE_TYPE_FLAT_TOP),
		.priority = 4U,
		.offline_timeout_ms = 6000U,
		.action_mask = SYS_HEALTH_ACTION_LOG,
		.offline_first_func = health_offline_first,
		.online_first_func = health_online_first,
	},
};

static const uint16_t field_events[] = {
	CAR_HEALTH_EVENT_BMS,
	CAR_HEALTH_EVENT_MPPT,
	CAR_HEALTH_EVENT_LASER1,
	CAR_HEALTH_EVENT_LASER2,
	CAR_HEALTH_EVENT_CCTV,
	CAR_HEALTH_EVENT_BRIDGE,
	CAR_HEALTH_EVENT_NET_PROBE,
};

static bool sleep_state;

void car_health_sleep_update(bool sleeping)
{
	if (sleeping == sleep_state) {
		return;
	}
	sleep_state = sleeping;
	for (size_t i = 0; i < ARRAY_SIZE(field_events); i++) {
		if (sleeping) {
			sys_health_event_disable(field_events[i]);
		} else {
			sys_health_event_enable(field_events[i]);
		}
	}
	LOG_INF("health field events %s", sleeping ? "disabled (sleep)" :
					      "enabled (wake)");
}

static void dfu_gate(bool upload_active)
{
	if (upload_active) {
		sys_health_event_disable(CAR_HEALTH_EVENT_NET_PROBE);
		LOG_INF("DFU upload active: net watchdog gated");
	} else {
		sys_health_event_enable(CAR_HEALTH_EVENT_NET_PROBE);
		sys_health_event_report(CAR_HEALTH_EVENT_NET_PROBE);
		LOG_INF("DFU upload done: net watchdog resumed");
	}
}

#if defined(CONFIG_MCUMGR_GRP_IMG)
static struct mgmt_callback img_cb;

static enum mgmt_cb_return img_dfu_gate_cb(uint32_t event,
					   enum mgmt_cb_return prev_status,
					   int32_t *rc, uint16_t *group,
					   bool *abort_more, void *data,
					   size_t data_size)
{
	ARG_UNUSED(prev_status);
	ARG_UNUSED(rc);
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);
	ARG_UNUSED(data);
	ARG_UNUSED(data_size);

	switch (event) {
	case MGMT_EVT_OP_IMG_MGMT_DFU_STARTED:
		dfu_gate(true);
		break;
	case MGMT_EVT_OP_IMG_MGMT_DFU_PENDING:
	case MGMT_EVT_OP_IMG_MGMT_DFU_CONFIRMED:
	case MGMT_EVT_OP_IMG_MGMT_DFU_STOPPED:
		dfu_gate(false);
		break;
	default:
		break;
	}
	return MGMT_CB_OK;
}
#endif

static int car_health_init(void)
{
	const struct sys_health_time_provider time_provider = {
#if defined(CONFIG_TIME_MANAGER_SERVICE)
		.get_unix_time_s = health_time_get_unix_s,
#else
		.get_unix_time_s = NULL,
#endif
	};
	int ret;

	ret = sys_health_init(health_events, ARRAY_SIZE(health_events),
			      &time_provider);
	if (ret != 0) {
		LOG_ERR("system health init failed: %d", ret);
		return ret;
	}

#if defined(CONFIG_MCUMGR_GRP_IMG)
	img_cb.event_id = MGMT_EVT_OP_IMG_MGMT_DFU_STARTED |
			  MGMT_EVT_OP_IMG_MGMT_DFU_PENDING |
			  MGMT_EVT_OP_IMG_MGMT_DFU_CONFIRMED |
			  MGMT_EVT_OP_IMG_MGMT_DFU_STOPPED;
	img_cb.callback = img_dfu_gate_cb;
	mgmt_callback_register(&img_cb);
#endif

	LOG_INF("car health ready: net_probe_timeout=%u ms",
		(unsigned int)net_probe_offline_timeout_ms());
	return 0;
}

/* APPLICATION 80: after time manager (40) / network manager (30), before
 * the watchdog feed backend (90) and business event reporting.
 */
SYS_INIT(car_health_init, APPLICATION, 80);
