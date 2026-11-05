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
#include "modbus_data_model.h"
#include "system_def.h"

#if defined(CONFIG_TIME_MANAGER_SERVICE)
#include "time_manager_service.h"
#endif
#if defined(CONFIG_MCUMGR_GRP_IMG)
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt_callbacks.h>
#endif

LOG_MODULE_REGISTER(car_health, CONFIG_LOG_DEFAULT_LEVEL);

#if defined(CONFIG_SYS_HEALTH_ICMP_PROBE)
#define CAR_HEALTH_NET_ACTIVE 1
#define CAR_HEALTH_NET_TIMEOUT \
	((CONFIG_SYS_HEALTH_ICMP_PROBE_PERIOD_MS * \
	  CONFIG_SYS_HEALTH_ICMP_PROBE_MAX_CONSECUTIVE_FAILURES) + \
	 CONFIG_SYS_HEALTH_ICMP_PROBE_TIMEOUT_MS)
#define CAR_HEALTH_NET_ENABLE true
#define CAR_HEALTH_NET_ACTION \
	(SYS_HEALTH_ACTION_LOG | SYS_HEALTH_ACTION_SET_DEGRADED | \
	 SYS_HEALTH_ACTION_STOP_WATCHDOG_FEED)
#else
#define CAR_HEALTH_NET_ACTIVE 0
#define CAR_HEALTH_NET_TIMEOUT 0U
#define CAR_HEALTH_NET_ENABLE false
#define CAR_HEALTH_NET_ACTION 0U
#endif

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
	{ CAR_HEALTH_EVENT_IMU,    OFFLINE_LOG_CAT_IMU,    "IMU" },
#endif
};

/*
 * Health callbacks are the single owner of the readable/error state
 * registers. Polling threads only report successful reads/probes and update
 * measured input values; they no longer toggle online/offline coils.
 */
static void health_apply_module_state(uint16_t event, bool offline)
{
	switch (event) {
	case CAR_HEALTH_EVENT_BMS:
		(void)modbus_data_model_write_coil(COIL_REG_BMS_IS_READABLE,
						  offline ? 1U : 0U);
		if (offline) {
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_BATTERY,
				BMS_INPUT_OFFLINE_SENTINEL);
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_DISCHARGE_TIME,
				BMS_INPUT_OFFLINE_SENTINEL);
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_REMAIN_CHARGE_TIME,
				BMS_INPUT_OFFLINE_SENTINEL);
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_TOTAL_VOLTAGE,
				BMS_INPUT_OFFLINE_SENTINEL);
			(void)modbus_data_model_write_input(
				INPUT_REG_BMS_TOTAL_CURRENT,
				BMS_INPUT_OFFLINE_SENTINEL);
			(void)modbus_data_model_write_coil(
				COIL_REG_BMS_IS_CHARGING, 0);
		}
		break;
	case CAR_HEALTH_EVENT_MPPT:
		(void)modbus_data_model_write_coil(COIL_REG_MPPT_IS_READABLE,
						  offline ? 1U : 0U);
		if (offline) {
			(void)modbus_data_model_write_input(
				INPUT_REG_MPPT_CHARGE_STATUS,
				MPPT_INPUT_OFFLINE_SENTINEL);
		}
		break;
	case CAR_HEALTH_EVENT_LASER1:
		(void)modbus_data_model_write_coil(COIL_REG_LASER_01_IS_READABLE,
						  offline ? 1U : 0U);
		if (offline) {
			(void)modbus_data_model_write_input(
				INPUT_REG_LASER_01_DISTANCE, 0U);
		}
		break;
	case CAR_HEALTH_EVENT_LASER2:
		(void)modbus_data_model_write_coil(COIL_REG_LASER_02_IS_READABLE,
						  offline ? 1U : 0U);
		if (offline) {
			(void)modbus_data_model_write_input(
				INPUT_REG_LASER_02_DISTANCE, 0U);
		}
		break;
	case CAR_HEALTH_EVENT_CCTV:
		(void)modbus_data_model_write_coil(COIL_REG_ERR_STATUS_CCTV,
						  offline ? 1U : 0U);
		break;
	case CAR_HEALTH_EVENT_BRIDGE:
		(void)modbus_data_model_write_coil(COIL_REG_ERR_STATUS_BRIDGE,
						  offline ? 1U : 0U);
		break;
	case CAR_HEALTH_EVENT_IMU:
		(void)modbus_data_model_write_coil(COIL_REG_IMU_IS_READABLE,
						  offline ? 1U : 0U);
		if (offline) {
			/* Overwrite roll/pitch with INT32_MIN so the host
			 * cannot mistake the last attitude for a live
			 * measurement. The next successful sample
			 * (car_imu_bridge) writes the real values back. */
			(void)modbus_data_model_write_input(
				INPUT_REG_IMU_ROLL_HIGH,
				IMU_OFFLINE_SENTINEL_HIGH);
			(void)modbus_data_model_write_input(
				INPUT_REG_IMU_ROLL_LOW,
				IMU_OFFLINE_SENTINEL_LOW);
			(void)modbus_data_model_write_input(
				INPUT_REG_IMU_PITCH_HIGH,
				IMU_OFFLINE_SENTINEL_HIGH);
			(void)modbus_data_model_write_input(
				INPUT_REG_IMU_PITCH_LOW,
				IMU_OFFLINE_SENTINEL_LOW);
		}
		break;
	default:
		break;
	}
}

static void health_offline_first(const struct sys_health_event_status *st)
{
	health_apply_module_state(st->event, true);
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
	health_apply_module_state(st->event, false);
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
#if CAR_HEALTH_NET_ACTIVE
	{
		.event = CAR_HEALTH_EVENT_NET_PROBE,
		.name = "net_probe",
		.enable = CAR_HEALTH_NET_ENABLE,
		.priority = 2U,
		.offline_timeout_ms = CAR_HEALTH_NET_TIMEOUT,
		.action_mask = CAR_HEALTH_NET_ACTION,
		.action_delay_ms = 0U,
	},
#endif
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
	{
		/* Luffing-jib trolley only: the IMU is polled over Modbus RTU
		 * every CONFIG_IMU_SAMPLE_PERIOD_MS and reports right after
		 * every successful read. 5 s matches the laser modules: it
		 * covers the sampler's failure backoff (<= 1 s) and the IMU
		 * power-on time without delaying the recovery report. */
		.event = CAR_HEALTH_EVENT_IMU,
		.name = "imu",
		.enable = IS_ENABLED(CONFIG_CAR_CRANE_TYPE_LUFFING_JIB),
		.priority = 4U,
		.offline_timeout_ms = 5000U,
		.action_mask = SYS_HEALTH_ACTION_LOG,
		.offline_first_func = health_offline_first,
		.online_first_func = health_online_first,
	},
};

static const uint16_t field_events[] = {
#if CAR_HEALTH_NET_ACTIVE
	CAR_HEALTH_EVENT_NET_PROBE,
#endif
	CAR_HEALTH_EVENT_BMS,
	CAR_HEALTH_EVENT_MPPT,
	CAR_HEALTH_EVENT_LASER1,
	CAR_HEALTH_EVENT_LASER2,
	CAR_HEALTH_EVENT_CCTV,
	CAR_HEALTH_EVENT_BRIDGE,
	CAR_HEALTH_EVENT_IMU,
};

static bool sleep_state;

static bool car_health_event_enabled_by_product(uint16_t event)
{
	switch (event) {
	case CAR_HEALTH_EVENT_BMS:
	case CAR_HEALTH_EVENT_MPPT:
		return IS_ENABLED(CONFIG_CAR_ENABLE_BMS_MPPT);
	case CAR_HEALTH_EVENT_BRIDGE:
		return IS_ENABLED(CONFIG_CAR_CRANE_TYPE_FLAT_TOP);
	case CAR_HEALTH_EVENT_IMU:
		return IS_ENABLED(CONFIG_CAR_CRANE_TYPE_LUFFING_JIB);
	default:
		return true;
	}
}

void car_health_sleep_update(bool sleeping)
{
	if (sleeping == sleep_state) {
		return;
	}
	sleep_state = sleeping;
	for (size_t i = 0; i < ARRAY_SIZE(field_events); i++) {
		if (sleeping) {
			sys_health_event_disable(field_events[i]);
		} else if (car_health_event_enabled_by_product(field_events[i])) {
			sys_health_event_enable(field_events[i]);
		}
	}
	LOG_INF("health field events %s", sleeping ? "disabled (sleep)" :
					      "enabled (wake)");
}

static void dfu_gate(bool upload_active)
{
#if CAR_HEALTH_NET_ACTIVE
	if (upload_active) {
		sys_health_event_disable(CAR_HEALTH_EVENT_NET_PROBE);
		LOG_INF("DFU upload active: net watchdog gated");
	} else {
		sys_health_event_enable(CAR_HEALTH_EVENT_NET_PROBE);
		sys_health_event_report(CAR_HEALTH_EVENT_NET_PROBE);
		LOG_INF("DFU upload done: net watchdog resumed");
	}
#else
	LOG_DBG("DFU gate: net watchdog disabled in this build");
#endif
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

	LOG_INF("car health ready: net watchdog %s",
		CAR_HEALTH_NET_ACTIVE ? "enabled" : "disabled");
	return 0;
}

/* APPLICATION 80: after time manager (40) / network manager (30), before
 * the watchdog feed backend (90) and business event reporting.
 */
SYS_INIT(car_health_init, APPLICATION, 80);
