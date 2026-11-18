/*
 * car_supervisor.c - system status aggregation, power control, and CCTV /
 * bridge online probing.
 * Ported from app_sys_monitor.c of the CubeMX firmware.
 */
#include "car_supervisor.h"

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>

#include <zephyr/net/icmp.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/socket.h>
#include <zephyr/shell/shell.h>

#include "board.h"
#include "modbus_data_model.h"
#include "system_def.h"
#include "offline_log_service.h"
#include "car_health.h"
#include "network_manager_service.h"
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
LOG_MODULE_REGISTER(car_supervisor, CONFIG_LOG_DEFAULT_LEVEL);

static uint16_t last_reported_status = 1U;
static uint16_t last_error_mask;


/* ------------------------------------------------------------------ */
/* System status aggregation (1 s period)                              */
/* ------------------------------------------------------------------ */

/*
 * HOLDING_REG_SYSTEM_STATUS is the numeric value the host polls; the console
 * prints the same state as text so a log can be read without the register
 * table (1 normal / 2 sleep / 3 error, see src/system_def.h).
 */
static const char *car_main_status_name(uint16_t status)
{
	switch (status) {
	case 1U:
		return "normal";
	case 2U:
		return "sleep";
	case 3U:
		return "error";
	default:
		return "unknown";
	}
}

struct car_status_fault {
	const char *name;
	bool failed;
};

/* Fill buf with the modules that currently report a fault, e.g. "bms,cctv". */
static void car_status_faults_text(char *buf, size_t len,
				   const struct car_status_fault *faults,
				   size_t count)
{
	size_t used = 0U;

	if (len == 0U) {
		return;
	}
	buf[0] = '\0';

	for (size_t i = 0U; i < count; i++) {
		int n;

		if (!faults[i].failed) {
			continue;
		}

		n = snprintf(buf + used, len - used, "%s%s",
			     (used != 0U) ? ", " : "", faults[i].name);
		if (n < 0) {
			break;
		}
		if ((size_t)n >= len - used) {
			break; /* Truncated: the buffer is full. */
		}
		used += (size_t)n;
	}
}

/*
 * Publish the aggregated status: the register the host polls, the console line
 * and the offline-log transitions. The sleep state goes through here as well,
 * so entering sleep is recorded and the error set is dropped - a fault that is
 * still present on wake-up is then reported again by the error-set check.
 */
static void car_report_main_status(uint16_t status, const char *faults)
{
	if (status != last_reported_status) {
		last_reported_status = status;
		if (status == 2U) {
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_INF,
						"system entered sleep state");
		} else if (status == 1U) {
			(void)offline_log_event(OFFLINE_LOG_CAT_SYSTEM,
						OFFLINE_LOG_LEVEL_INF,
						"system status normal crane=%s",
						CAR_CRANE_TYPE_NAME);
		}
	}

	if (status == 3U) {
		/* Append the modules behind the error state. */
		LOG_ERR_RATELIMIT("car_main_status: %s (%s)",
				  car_main_status_name(status), faults);
	} else {
		LOG_INF_RATELIMIT("car_main_status: %s",
				  car_main_status_name(status));
	}

	(void)modbus_data_model_write_holding(HOLDING_REG_SYSTEM_STATUS, status);
}

static void process_sys_monitor_logic(void)
{
	bool temp_sleep_flag = false;
	bool err_laser1 = false;
	bool err_laser2 = false;
	bool err_cctv = false;
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	bool err_bms = false;
	bool err_mppt = false;
	bool err_bridge = false;
#else
	bool err_imu = false;
#endif

	(void)modbus_data_model_read_coil(COIL_REG_IS_IN_SLEEP_STATUS,
					 &temp_sleep_flag);
	is_power_sleep_flag = temp_sleep_flag;
	car_health_sleep_update(is_power_sleep_flag == 1U);

	if (is_power_sleep_flag == 1U) {
		car_main_status = 2U; /* sleep */
		/* Drop the error set so the same fault is reported again when the
		 * car wakes up. */
		last_error_mask = 0U;
		car_report_main_status(car_main_status, "");
		return;
	}

	(void)modbus_data_model_read_coil(COIL_REG_LASER_01_IS_READABLE,
					 &err_laser1);
	(void)modbus_data_model_read_coil(COIL_REG_LASER_02_IS_READABLE,
					 &err_laser2);
	(void)modbus_data_model_read_coil(COIL_REG_ERR_STATUS_CCTV, &err_cctv);

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	(void)modbus_data_model_read_coil(COIL_REG_BMS_IS_READABLE, &err_bms);
	(void)modbus_data_model_read_coil(COIL_REG_MPPT_IS_READABLE, &err_mppt);
	(void)modbus_data_model_read_coil(COIL_REG_ERR_STATUS_BRIDGE, &err_bridge);

	if (err_bms == 1U || err_mppt == 1U || err_laser1 == 1U ||
	    err_laser2 == 1U || err_cctv == 1U || err_bridge == 1U) {
		car_main_status = 3U; /* error */
	} else {
		car_main_status = 1U; /* normal */
	}
#else
	/* Luffing-jib trolley: the IMU replaces BMS/MPPT/bridge. */
	(void)modbus_data_model_read_coil(COIL_REG_IMU_IS_READABLE, &err_imu);

	if (err_laser1 == 1U || err_laser2 == 1U || err_cctv == 1U ||
	    err_imu == 1U) {
		car_main_status = 3U;
	} else {
		car_main_status = 1U;
	}
#endif

	uint16_t err_mask = 0U;

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	if (err_bms) {
		err_mask |= BIT(0);
	}
	if (err_mppt) {
		err_mask |= BIT(1);
	}
#endif
	if (err_laser1) {
		err_mask |= BIT(2);
	}
	if (err_laser2) {
		err_mask |= BIT(3);
	}
	if (err_cctv) {
		err_mask |= BIT(4);
	}
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	if (err_bridge) {
		err_mask |= BIT(5);
	}
#else
	if (err_imu) {
		err_mask |= BIT(6);
	}
#endif

	char faults[48];
	const struct car_status_fault fault_list[] = {
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
		{ "bms", err_bms },
		{ "mppt", err_mppt },
#endif
		{ "laser1", err_laser1 },
		{ "laser2", err_laser2 },
		{ "cctv", err_cctv },
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
		{ "bridge", err_bridge },
#else
		{ "imu", err_imu },
#endif
	};

	car_status_faults_text(faults, sizeof(faults), fault_list,
			       ARRAY_SIZE(fault_list));

	if (car_main_status == 3U) {
		/* Log both the first error and later changes of the error set
		 * (e.g. CCTV first, bridge a second later). */
		if (err_mask != last_error_mask) {
			last_error_mask = err_mask;
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
			(void)offline_log_event(
				OFFLINE_LOG_CAT_SYSTEM,
				OFFLINE_LOG_LEVEL_ERR,
				"system status error crane=flat-top "
				"bms=%d mppt=%d laser1=%d laser2=%d "
				"cctv=%d bridge=%d",
				(int)err_bms, (int)err_mppt,
				(int)err_laser1, (int)err_laser2,
				(int)err_cctv, (int)err_bridge);
#else
			(void)offline_log_event(
				OFFLINE_LOG_CAT_SYSTEM,
				OFFLINE_LOG_LEVEL_ERR,
				"system status error crane=luffing-jib "
				"laser1=%d laser2=%d cctv=%d imu=%d",
				(int)err_laser1, (int)err_laser2,
				(int)err_cctv, (int)err_imu);
#endif
		}
	} else if (car_main_status == 1U) {
		last_error_mask = 0U;
	}

	car_report_main_status(car_main_status, faults);
}

/* ------------------------------------------------------------------ */
/* Power control (1 s period)                                          */
/* ------------------------------------------------------------------ */
/* All rails on the V3 board are active high (GPIO_ACTIVE_HIGH in the DTS). */
static void set_laser_power(bool on)
{
	GPIO_WRITE(laser_en_gpio, on);
	(void)modbus_data_model_write_coil(COIL_REG_STATUS_LASER, on ? 0U : 1U);
}

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
static void set_bridge_power(bool on)
{
	GPIO_WRITE(bridge_ct_gpio, on);
	(void)modbus_data_model_write_coil(COIL_REG_STATUS_BRIDGE, on ? 0U : 1U);
}
#endif

static void set_cctv_power(bool on)
{
	GPIO_WRITE(cctv_ct_gpio, on);
	(void)modbus_data_model_write_coil(COIL_REG_STATUS_CCTV, on ? 0U : 1U);
}

#define LASER_RECOVERY_POWER_OFF_MS 1000U
#define LASER_RECOVERY_RETRY_MS     5000U
#define LASER_RECOVERY_MAX_ATTEMPTS 3U

enum laser_recovery_state {
	LASER_RECOVERY_IDLE,
	LASER_RECOVERY_WAIT_ONLINE,
	LASER_RECOVERY_POWERED_OFF,
	LASER_RECOVERY_EXHAUSTED,
};

static enum laser_recovery_state laser_recovery_state;
static uint8_t laser_recovery_attempts;
static int64_t laser_recovery_next_action_ms;

static void laser_recovery_reset(void)
{
	laser_recovery_state = LASER_RECOVERY_IDLE;
	laser_recovery_attempts = 0U;
	laser_recovery_next_action_ms = 0;
}

static void laser_recovery_begin_wait(int64_t now_ms)
{
	laser_recovery_state = LASER_RECOVERY_WAIT_ONLINE;
	laser_recovery_attempts = 0U;
	laser_recovery_next_action_ms = now_ms + LASER_RECOVERY_RETRY_MS;
}

static void process_laser_recovery(void)
{
	bool laser_cmd = false;
	bool laser_power_status = false;
	bool laser1_offline = false;
	bool laser2_offline = false;
	const int64_t now_ms = k_uptime_get();

	(void)modbus_data_model_read_coil(COIL_REG_CMD_LASER_EN, &laser_cmd);
	(void)modbus_data_model_read_coil(COIL_REG_STATUS_LASER,
					 &laser_power_status);
	(void)modbus_data_model_read_coil(COIL_REG_LASER_01_IS_READABLE,
					 &laser1_offline);
	(void)modbus_data_model_read_coil(COIL_REG_LASER_02_IS_READABLE,
					 &laser2_offline);

	/* Never fight a deliberate host power-off. */
	if (laser_cmd == 1U) {
		laser_recovery_reset();
		return;
	}

	if (laser_recovery_state == LASER_RECOVERY_POWERED_OFF) {
		if (laser_power_status == 0U) {
			/* Power was restored outside the recovery state machine. */
			laser_recovery_begin_wait(now_ms);
			return;
		}
		if (now_ms < laser_recovery_next_action_ms) {
			return;
		}

		set_laser_power(true);
		laser_recovery_state = LASER_RECOVERY_WAIT_ONLINE;
		laser_recovery_next_action_ms =
			now_ms + LASER_RECOVERY_RETRY_MS;
		LOG_INF("Laser rail ON after recovery attempt %u/%u",
			laser_recovery_attempts, LASER_RECOVERY_MAX_ATTEMPTS);
		(void)offline_log_event(
			OFFLINE_LOG_CAT_LASER, OFFLINE_LOG_LEVEL_INF,
			"laser rail restored after power-cycle attempt %u/%u",
			laser_recovery_attempts, LASER_RECOVERY_MAX_ATTEMPTS);
		return;
	}

	if (laser_power_status == 1U) {
		laser_recovery_reset();
		return;
	}

	if (!laser1_offline && !laser2_offline) {
		if (laser_recovery_state != LASER_RECOVERY_IDLE &&
		    laser_recovery_attempts != 0U) {
			LOG_INF("Laser recovery: both modules online, counters cleared");
			(void)offline_log_event(
				OFFLINE_LOG_CAT_LASER, OFFLINE_LOG_LEVEL_INF,
				"both lasers online, laser recovery counter cleared");
		}
		laser_recovery_reset();
		return;
	}

	if (laser_recovery_state == LASER_RECOVERY_EXHAUSTED) {
		return;
	}
	if (laser_recovery_state == LASER_RECOVERY_WAIT_ONLINE &&
	    now_ms < laser_recovery_next_action_ms) {
		return;
	}
	if (laser_recovery_attempts >= LASER_RECOVERY_MAX_ATTEMPTS) {
		laser_recovery_state = LASER_RECOVERY_EXHAUSTED;
		LOG_ERR("Laser recovery exhausted after %u attempts; giving up "
			"until both modules return online",
			laser_recovery_attempts);
		(void)offline_log_event(
			OFFLINE_LOG_CAT_LASER, OFFLINE_LOG_LEVEL_ERR,
			"laser recovery exhausted after %u attempts",
			laser_recovery_attempts);
		return;
	}

	laser_recovery_attempts++;
	set_laser_power(false);
	laser_recovery_state = LASER_RECOVERY_POWERED_OFF;
	laser_recovery_next_action_ms =
		now_ms + LASER_RECOVERY_POWER_OFF_MS;
	LOG_WRN("Laser offline (%s), shared rail power-cycle attempt %u/%u",
		(laser1_offline && laser2_offline) ? "laser_01,laser_02" :
		(laser1_offline ? "laser_01" : "laser_02"),
		laser_recovery_attempts, LASER_RECOVERY_MAX_ATTEMPTS);
	(void)offline_log_event(
		OFFLINE_LOG_CAT_LASER, OFFLINE_LOG_LEVEL_WRN,
		"laser offline (%s), shared rail power-cycle attempt %u/%u",
		(laser1_offline && laser2_offline) ? "laser_01,laser_02" :
		(laser1_offline ? "laser_01" : "laser_02"),
		laser_recovery_attempts, LASER_RECOVERY_MAX_ATTEMPTS);
}

/* ------------------------------------------------------------------ */
/* Device auto recovery: power-cycle the remote device after it has    */
/* been unreachable for a while, instead of resetting the MCU.         */
/*                                                                     */
/* On the V3 main board CCTV and bridge have independent rails         */
/* (PF5_CCTV_CT / PF4_WQ_CT), so each device is restarted on its own   */
/* and keeps its own power-on boot grace (default 90 s; CCTV typically */
/* needs ~50 s to come up).                                            */
/* ------------------------------------------------------------------ */

#define NETDEV_FAIL_BEFORE_CYCLE 10U    /* ~10 s of failed probes */
#define NETDEV_MAX_RESTARTS      5U     /* auto restart attempts */
#define NETDEV_POWER_OFF_MS      5000U

struct netdev_guard {
	const char *name;
	void (*set_power)(bool on);
	uint16_t fail_count;
	uint16_t restart_count;
	bool abnormal;
	bool power_cycle_pending;
	int64_t grace_until_ms;
	int64_t power_on_at_ms;
	int8_t log_result;   /* last logged probe result, -1 = nothing yet */
};

/* Probe result as printed on the console (see netdev_log_state()). */
enum netdev_log_result {
	NETDEV_LOG_ONLINE,
	NETDEV_LOG_OFFLINE_GRACE,
	NETDEV_LOG_OFFLINE,
};

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
#define BRIDGE_MANUAL_POWER_OFF_MS 30000U
#endif

static struct netdev_guard cctv_guard = {
	.name = "CCTV",
	.set_power = set_cctv_power,
	.log_result = -1,
};

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
static struct netdev_guard bridge_guard = {
	.name = "bridge",
	.set_power = set_bridge_power,
	.log_result = -1,
};
#endif

static bool netdev_grace_started;
static bool netdev_local_ready;
static bool netdev_health_suspended;
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
static bool bridge_manual_off_active;
static int64_t bridge_manual_restore_at_ms;
#endif

/*
 * Print the probe result once per state change. The probe itself runs every
 * second, so a per-probe log repeated the same line forever (and its
 * LOG_*_RATELIMIT() companion "Skipped N messages" as well). The transitions
 * are what matters, and they are recorded in the offline log too.
 */
static void netdev_log_state(struct netdev_guard *g,
			     enum netdev_log_result result)
{
	if ((int)g->log_result == (int)result) {
		return;
	}
	g->log_result = (int8_t)result;

	switch (result) {
	case NETDEV_LOG_ONLINE:
		LOG_INF("%s Service is ONLINE!", g->name);
		break;
	case NETDEV_LOG_OFFLINE_GRACE:
		LOG_WRN("%s service is OFFLINE (boot grace, "
			"power-cycle disabled)", g->name);
		break;
	default:
		LOG_ERR("%s Service is OFFLINE!!!", g->name);
		break;
	}
}

/* (Re)start the boot grace of one device after it was powered on. */
static void netdev_start_grace(struct netdev_guard *g)
{
	g->grace_until_ms = k_uptime_get() + CONFIG_CAR_NETDEV_BOOT_GRACE_MS;
	g->fail_count = 0U;
}

/* Boot / wake-up: both devices just got power (or were already running). */
static void netdev_reset_shared_grace(void)
{
	netdev_start_grace(&cctv_guard);
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	netdev_start_grace(&bridge_guard);
#endif
}

static void netdev_power_cycle(struct netdev_guard *g)
{
	LOG_ERR("%s unreachable, power cycle attempt %u",
		g->name, (unsigned int)(g->restart_count + 1U));
	(void)offline_log_event(OFFLINE_LOG_CAT_NETWORK,
				OFFLINE_LOG_LEVEL_ERR,
				"%s unreachable >%u s, power cycle attempt %u",
				g->name, NETDEV_FAIL_BEFORE_CYCLE,
				(unsigned int)(g->restart_count + 1U));

	/* Keep the shared probe thread running while this device is off. */
	g->set_power(false);
	g->power_on_at_ms = k_uptime_get() + NETDEV_POWER_OFF_MS;
	g->power_cycle_pending = true;
}

/* Returns true while the device is still in its power-off interval. */
static bool netdev_power_cycle_update(struct netdev_guard *g, int64_t now_ms)
{
	if (!g->power_cycle_pending) {
		return false;
	}
	if (now_ms < g->power_on_at_ms) {
		return true;
	}

	g->set_power(true);
	g->power_cycle_pending = false;
	g->restart_count++;
	netdev_start_grace(g);
	return false;
}

static void netdev_probe_result(struct netdev_guard *g, bool online)
{
	if (g == NULL || g->abnormal || g->power_cycle_pending) {
		return;
	}

	if (online) {
		g->fail_count = 0U;
		if (g->restart_count != 0U || g->abnormal) {
			LOG_INF("%s reachable again, auto-recovery counters reset "
				"(previous restarts=%u)",
				g->name, (unsigned int)g->restart_count);
			(void)offline_log_event(
				OFFLINE_LOG_CAT_NETWORK,
				OFFLINE_LOG_LEVEL_INF,
				"%s reachable again, auto power-cycle retry "
				"counter reset", g->name);
			g->restart_count = 0U;
			g->abnormal = false;
		}
		return;
	}

	/* Failures inside the boot grace window are not counted and must not
	 * trigger a power cycle; only the real online state is propagated (the
	 * health reporting path handles that separately). */
	if (k_uptime_get() < g->grace_until_ms) {
		return;
	}

	g->fail_count++;
	if (g->fail_count < NETDEV_FAIL_BEFORE_CYCLE) {
		return;
	}

	if (g->restart_count >= NETDEV_MAX_RESTARTS) {
		g->abnormal = true;
		LOG_ERR("%s abnormal after %u auto power cycles; manual "
			"restart required", g->name,
			(unsigned int)g->restart_count);
		(void)offline_log_event(OFFLINE_LOG_CAT_NETWORK,
					OFFLINE_LOG_LEVEL_ERR,
					"%s abnormal after %u auto power "
					"cycles; manual restart required",
					g->name,
					(unsigned int)g->restart_count);
		return;
	}

	netdev_power_cycle(g);
}

static void netdev_reset_state(struct netdev_guard *g)
{
	if (g->power_cycle_pending) {
		g->set_power(true);
		g->power_cycle_pending = false;
	}
	g->fail_count = 0U;
	g->restart_count = 0U;
	g->abnormal = false;
}

static int cmd_netguard_status(const struct shell *shell, size_t argc,
			       char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(shell,
		    "CCTV  fail=%u restart=%u abnormal=%d",
		    (unsigned int)cctv_guard.fail_count,
		    (unsigned int)cctv_guard.restart_count,
		    (int)cctv_guard.abnormal);
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	shell_print(shell,
		    "bridge fail=%u restart=%u abnormal=%d",
		    (unsigned int)bridge_guard.fail_count,
		    (unsigned int)bridge_guard.restart_count,
		    (int)bridge_guard.abnormal);
#endif
	return 0;
}

static int cmd_netguard_clear(const struct shell *shell, size_t argc,
			      char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	netdev_reset_state(&cctv_guard);
	cctv_guard.grace_until_ms = 0;
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	netdev_reset_state(&bridge_guard);
	bridge_guard.grace_until_ms = 0;
#endif
	(void)offline_log_event(OFFLINE_LOG_CAT_NETWORK,
				OFFLINE_LOG_LEVEL_INF,
				"netguard counters cleared manually");
	shell_print(shell, "netguard counters cleared");
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	netguard_cmds,
	SHELL_CMD(status, NULL, "Show network device auto-recovery state.",
		  cmd_netguard_status),
	SHELL_CMD(clear, NULL, "Clear auto-recovery counters (manual ack).",
		  cmd_netguard_clear),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(netguard, &netguard_cmds,
		   "CCTV/bridge auto power-cycle commands.", NULL);

static void power_control_logic(void)
{
	bool reboot_cmd = false;
	bool sleep_cmd = false;
	bool sleep_status = false;
	bool cmd = false;
	bool status = false;

	/* ---------------- system reboot ---------------- */
	(void)modbus_data_model_read_coil(COIL_REG_CMD_REBOOT, &reboot_cmd);
	if (reboot_cmd == 1U) {
		LOG_INF("[SYS] Reboot command received, reset in 1 s...");
		(void)offline_log_event(OFFLINE_LOG_CAT_SYSTEM,
					OFFLINE_LOG_LEVEL_WRN,
					"reboot command received from host");
		(void)offline_log_sync();
		(void)modbus_data_model_write_coil(COIL_REG_CMD_REBOOT, 0);
		k_msleep(1000);
		sys_reboot(SYS_REBOOT_COLD);
	}

	/* ---------------- sleep mode ---------------- */
	(void)modbus_data_model_read_coil(COIL_REG_IS_ENTRY_SLEEP_CMD, &sleep_cmd);
	(void)modbus_data_model_read_coil(COIL_REG_IS_IN_SLEEP_STATUS, &sleep_status);

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	if (sleep_cmd == 1U) {
		if (sleep_status == 0U) {
			LOG_INF("Enter SLEEP Mode: laser/CCTV/bridge rails off");
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_INF,
						"entering soft sleep, laser, "
						"CCTV and bridge rails off");
			netdev_reset_state(&cctv_guard);
			netdev_reset_state(&bridge_guard);
			set_laser_power(false);
			laser_recovery_reset();
			set_cctv_power(false);
			set_bridge_power(false);
			(void)modbus_data_model_write_coil(
				COIL_REG_CMD_BRIDGE_EN, 0U);
			bridge_manual_off_active = false;
			is_power_sleep_flag = 1U;
			(void)modbus_data_model_write_coil(COIL_REG_IS_IN_SLEEP_STATUS, 1U);
		}
		return;
	}

	if (sleep_cmd == 0U && sleep_status == 1U) {
		LOG_INF("Exit SLEEP Mode");
		(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"exiting soft sleep, laser, CCTV and bridge "
					"rails on");
		set_laser_power(true);
		laser_recovery_begin_wait(k_uptime_get());
		set_cctv_power(true);
		(void)modbus_data_model_write_coil(COIL_REG_CMD_BRIDGE_EN, 0U);
		set_bridge_power(true);
		bridge_manual_off_active = false;
		is_power_sleep_flag = 0U;
		(void)modbus_data_model_write_coil(COIL_REG_IS_IN_SLEEP_STATUS, 0U);
		netdev_start_grace(&cctv_guard);
		netdev_start_grace(&bridge_guard);
	}
#else
	/*
	 * The luffing-jib version does not implement soft sleep or STANDBY.
	 * Ignore C8 and make sure a stale C28 cannot suspend its services.
	 */
	if (sleep_cmd == 1U || sleep_status == 1U) {
		(void)modbus_data_model_write_coil(COIL_REG_IS_ENTRY_SLEEP_CMD, 0U);
		(void)modbus_data_model_write_coil(COIL_REG_IS_IN_SLEEP_STATUS, 0U);
	}
	is_power_sleep_flag = 0U;
#endif

	/* ---------------- individual rail commands ---------------- */
	(void)modbus_data_model_read_coil(COIL_REG_CMD_LASER_EN, &cmd);
	(void)modbus_data_model_read_coil(COIL_REG_STATUS_LASER, &status);
	if (cmd == 1U) {
		if (status == 0U) {
			LOG_INF("LASER Power OFF");
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_WRN,
						"laser power rail off");
			set_laser_power(false);
		}
		laser_recovery_reset();
	} else if (status == 1U &&
		   laser_recovery_state != LASER_RECOVERY_POWERED_OFF) {
		LOG_INF("LASER Power ON");
		(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"laser power rail on");
		set_laser_power(true);
		laser_recovery_begin_wait(k_uptime_get());
	}
	process_laser_recovery();

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	/*
	 * Bridge rail (C5 command / C29 status): V3 has its own 12V_WQ switch.
	 * C5=1 is a temporary power-off request because cutting the bridge also
	 * cuts the path to the external host. Restore automatically after 30 s
	 * and clear C5 so the command cannot keep the bridge off indefinitely.
	 */
	(void)modbus_data_model_read_coil(COIL_REG_CMD_BRIDGE_EN, &cmd);
	(void)modbus_data_model_read_coil(COIL_REG_STATUS_BRIDGE, &status);

	if (bridge_manual_off_active) {
		const int64_t now_ms = k_uptime_get();
		const bool host_cancelled = (cmd == 0U);
		const bool timeout = (now_ms >= bridge_manual_restore_at_ms);

		if (host_cancelled || timeout) {
			set_bridge_power(true);
			(void)modbus_data_model_write_coil(
				COIL_REG_CMD_BRIDGE_EN, 0U);
			bridge_manual_off_active = false;
			netdev_start_grace(&cctv_guard);
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
			netdev_start_grace(&bridge_guard);
#endif
			LOG_INF("BRIDGE Power ON (%s)",
				host_cancelled ? "host cancellation" :
						 "30 s timeout");
			(void)offline_log_event(
				OFFLINE_LOG_CAT_POWER, OFFLINE_LOG_LEVEL_INF,
				"bridge power rail restored after %s",
				host_cancelled ? "host cancellation" :
						 "30 s timeout");
		}
	} else {
		bool bridge_auto_off = false;

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
		/* The auto-recovery state machine owns the rail while it cycles it. */
		bridge_auto_off = bridge_guard.power_cycle_pending;
#endif
		if (!bridge_auto_off && cmd == 0U && status == 1U) {
			LOG_INF("BRIDGE Power ON");
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_INF,
						"bridge power rail on");
			set_bridge_power(true);
		} else if (!bridge_auto_off && cmd == 1U && status == 0U) {
			LOG_WRN("BRIDGE Power OFF for 30 s");
			(void)offline_log_event(
				OFFLINE_LOG_CAT_POWER, OFFLINE_LOG_LEVEL_WRN,
				"bridge power rail off, automatic restore in 30 s");
			set_bridge_power(false);
			bridge_manual_off_active = true;
			bridge_manual_restore_at_ms =
				k_uptime_get() + BRIDGE_MANUAL_POWER_OFF_MS;
		}
	}
#endif

	/* CCTV rail (C9 command / C31 status): independent 12V_CCTV switch. */
	(void)modbus_data_model_read_coil(COIL_REG_CMD_CCTV_EN, &cmd);
	(void)modbus_data_model_read_coil(COIL_REG_STATUS_CCTV, &status);
	if (cmd == 0U && status == 1U) {
		LOG_INF("CCTV Power ON");
		(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"cctv power rail on");
		set_cctv_power(true);
		netdev_start_grace(&cctv_guard);
	} else if (cmd == 1U && status == 0U) {
		LOG_INF("CCTV Power OFF");
		(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_WRN,
					"cctv power rail off");
		set_cctv_power(false);
	}
}

/*
 * Called right before entering STM32 standby (RTC scheduled power-off with the
 * hardware-standby coil set): cut every rail the car controls so the field
 * devices are off while the MCU is powered down. The pins float during
 * standby, which the hardware accepts.
 *
 * Soft sleep (sleep coil C8) is flat-top only: it cuts the laser, CCTV and
 * bridge rails while the MCU keeps running. The luffing-jib version has no
 * soft sleep or STANDBY path and keeps its Ethernet switch powered.
 */
void car_supervisor_standby_prepare(void)
{
#if !defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	return;
#endif

	LOG_INF("[PWR] standby: rails off");
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER, OFFLINE_LOG_LEVEL_INF,
				"standby: laser/bridge/cctv/12v/485/eth off");
#else
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER, OFFLINE_LOG_LEVEL_INF,
				"standby: laser/cctv/12v/485/eth off ");
#endif

	set_laser_power(false);
	laser_recovery_reset();
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	GPIO_WRITE(bridge_ct_gpio, 0);
	(void)modbus_data_model_write_coil(COIL_REG_STATUS_BRIDGE, 1U);
#endif
	set_cctv_power(false);
	GPIO_WRITE(rs485_en_gpio, 0);
	GPIO_WRITE(eth_en_gpio, 0);
	/* Master enable of the external 12V rail (PF3_BMQ_EN): last one off, so
	 * every device behind it (IMU, BMS/MPPT, camera) is unpowered too. */
	GPIO_WRITE(ext_12v_en_gpio, 0);
}

/*
 * Reached only when pwr_enter_standby() returned, i.e. the MCU did not power
 * down (a pending wake-up source refused STANDBY). The rails cut above have to
 * come back, otherwise the car keeps running without its field devices and
 * without a network and only a reboot could recover it. laser/bridge/CCTV are
 * re-applied by power_control_logic() from the host coil commands, so only the
 * supplies it does not drive are switched back on here.
 */
void car_supervisor_standby_restore(void)
{
#if !defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	return;
#endif

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	LOG_ERR("[PWR] standby not entered, restoring WQ/485/eth/12V rails");
	GPIO_WRITE(bridge_ct_gpio, 1);
	(void)modbus_data_model_write_coil(COIL_REG_STATUS_BRIDGE, 0U);
#else
	LOG_ERR("[PWR] standby not entered, restoring 485/eth/12V rails");
#endif
	GPIO_WRITE(rs485_en_gpio, 1);
	GPIO_WRITE(eth_en_gpio, 1);
	GPIO_WRITE(ext_12v_en_gpio, 1);
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER, OFFLINE_LOG_LEVEL_ERR,
				"standby entry failed, 485/eth/12V rails "
				"restored");
}

/* ------------------------------------------------------------------ */
/* ICMP probes for CCTV and bridge                                     */
/* ------------------------------------------------------------------ */
/*
 * Health monitoring checks device reachability with ICMP rather than HTTP
 * service readiness. This keeps a device online while its TCP service is
 * temporarily busy or restarting.
 */
#define NETDEV_ICMP_TIMEOUT_MS 1000

static struct net_icmp_ctx netdev_icmp_ctx;
static struct net_sockaddr_in netdev_icmp_target;
static K_SEM_DEFINE(netdev_icmp_reply_sem, 0, 1);
static bool netdev_icmp_initialized;
static uint16_t netdev_icmp_sequence;

static enum net_verdict netdev_icmp_reply_handler(
	struct net_icmp_ctx *ctx, struct net_pkt *pkt,
	struct net_icmp_ip_hdr *ip_hdr, struct net_icmp_hdr *icmp_hdr,
	void *user_data)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(pkt);
	ARG_UNUSED(icmp_hdr);
	ARG_UNUSED(user_data);

	if (ip_hdr == NULL || ip_hdr->family != AF_INET ||
	    ip_hdr->ipv4 == NULL) {
		return NET_CONTINUE;
	}

	if (!net_ipv4_addr_cmp_raw(ip_hdr->ipv4->src,
				   netdev_icmp_target.sin_addr.s4_addr)) {
		return NET_CONTINUE;
	}

	k_sem_give(&netdev_icmp_reply_sem);
	return NET_OK;
}

static int netdev_icmp_init(void)
{
	int ret;

	if (netdev_icmp_initialized) {
		return 0;
	}

	ret = net_icmp_init_ctx(&netdev_icmp_ctx, AF_INET,
				NET_ICMPV4_ECHO_REPLY, 0,
				netdev_icmp_reply_handler);
	if (ret == 0) {
		netdev_icmp_initialized = true;
	}

	return ret;
}

static int netdev_icmp_probe(const char *target_ip)
{
	struct net_icmp_ping_params params = {
		.identifier = (uint16_t)k_uptime_get_32(),
		.sequence = ++netdev_icmp_sequence,
		.data_size = 16U,
	};
	int ret;

	if (target_ip == NULL) {
		return -EINVAL;
	}

	netdev_icmp_target.sin_family = AF_INET;
	netdev_icmp_target.sin_port = 0;
	if (zsock_inet_pton(AF_INET, target_ip,
			    &netdev_icmp_target.sin_addr) != 1) {
		return -EINVAL;
	}

	ret = netdev_icmp_init();
	if (ret != 0) {
		return ret;
	}

	while (k_sem_take(&netdev_icmp_reply_sem, K_NO_WAIT) == 0) {
	}

	ret = net_icmp_send_echo_request(
		&netdev_icmp_ctx, NULL,
		(struct net_sockaddr *)&netdev_icmp_target, &params, NULL);
	if (ret != 0) {
		return ret;
	}

	if (k_sem_take(&netdev_icmp_reply_sem,
		       K_MSEC(NETDEV_ICMP_TIMEOUT_MS)) != 0) {
		return -ETIMEDOUT;
	}

	return 0;
}

/* ------------------------------------------------------------------ */
/* network_manager_service log noise                                   */
/* ------------------------------------------------------------------ */
/*
 * While the Ethernet carrier is down network_manager_service retries its
 * interface bring-up every CONFIG_NETWORK_MANAGER_IF_UP_RETRY_PERIOD_MS and
 * prints one warning per attempt: once the interface is administratively up
 * but not running (no carrier yet) net_if_up() answers -EALREADY, which the
 * module reports as a failure. That is an expected condition on a trolley
 * whose bridge is still booting or whose cable is unplugged, so the module is
 * kept at ERR level while the link is down and its compiled-in level is
 * restored as soon as the carrier is back.
 *
 * The submodule stays untouched; this narrows its runtime log filter
 * (CONFIG_LOG_RUNTIME_FILTERING), so the state changes still reach the offline
 * log through its event callbacks.
 */
static bool net_log_resolved;
static bool net_log_quiet;
static int16_t net_log_source_id;
static uint32_t net_log_normal_level;

static void net_log_quiet_set(bool quiet)
{
	if (!net_log_resolved) {
		int id = log_source_id_get("network_manager_service");

		net_log_resolved = true;
		if (id < 0) {
			/* Module not registered in this build. */
			return;
		}

		net_log_source_id = (int16_t)id;
		net_log_normal_level = log_filter_get(NULL,
						      Z_LOG_LOCAL_DOMAIN_ID,
						      net_log_source_id, false);
	}

	if (quiet == net_log_quiet) {
		return;
	}

	(void)log_filter_set(NULL, Z_LOG_LOCAL_DOMAIN_ID, net_log_source_id,
			     quiet ? LOG_LEVEL_ERR : net_log_normal_level);
	net_log_quiet = quiet;
}

static void net_probe_logic(void)
{
	struct network_manager_service_status net_st;

	if (is_power_sleep_flag == 1U || is_ota_updating == 1U) {
		return;
	}

	const int64_t now_ms = k_uptime_get();
	bool cctv_power_off = netdev_power_cycle_update(&cctv_guard, now_ms);
	bool cctv_manual_off = false;

	/*
	 * C9=1 deliberately removes CCTV power. Do not probe it while the host
	 * has requested it off; this must not suspend the bridge probe.
	 */
	(void)modbus_data_model_read_coil(COIL_REG_CMD_CCTV_EN,
					 &cctv_manual_off);
	cctv_power_off = cctv_power_off || cctv_manual_off;
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	bool bridge_power_off =
		netdev_power_cycle_update(&bridge_guard, now_ms);
	bool bridge_power_status = false;

	/*
	 * Do not count a deliberate C5 power-off as a failed ICMP probe. The
	 * manual 30 s restore is handled by power_control_logic().
	 */
	(void)modbus_data_model_read_coil(COIL_REG_STATUS_BRIDGE,
					 &bridge_power_status);
	bridge_power_off = bridge_power_off || (bridge_power_status == 1U);

	/*
	 * A deliberate bridge power-off also cuts the bridge-dependent network
	 * path to CCTV. Treat both probes as suspended for those 30 seconds so
	 * CCTV is not reported offline or power-cycled because of the bridge.
	 */
	cctv_power_off = cctv_power_off || bridge_manual_off_active;
#endif

	network_manager_service_get_status(&net_st);

	/* See net_log_quiet_set(): the 1 Hz bring-up retry is only noise while
	 * the Ethernet link is down. */
	net_log_quiet_set(!net_st.carrier_up);

	/* Never judge the remote devices before the local IPv4 stack is
	 * usable (carrier + preferred address); while it is not ready, both
	 * health events stay disabled so no fake online/offline is recorded. */
	if (!net_st.carrier_up || !net_st.ipv4_ready) {
		netdev_local_ready = false;
		if (!netdev_health_suspended) {
			netdev_health_suspended = true;
			sys_health_event_disable(CAR_HEALTH_EVENT_CCTV);
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
			sys_health_event_disable(CAR_HEALTH_EVENT_BRIDGE);
#endif
			LOG_INF("Local network not ready (carrier=%d ipv4=%d), "
				"CCTV/bridge health suspended",
				(int)net_st.carrier_up, (int)net_st.ipv4_ready);
		}
		LOG_INF_RATELIMIT("Waiting for local IPv4 before "
				  "CCTV/bridge probes");
		return;
	}

	if (!netdev_local_ready) {
		netdev_local_ready = true;
		/* Grace is measured from the moment the local network is ready. */
		netdev_reset_shared_grace();
		netdev_grace_started = true;
		if (netdev_health_suspended) {
			netdev_health_suspended = false;
			sys_health_event_enable(CAR_HEALTH_EVENT_CCTV);
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
			sys_health_event_enable(CAR_HEALTH_EVENT_BRIDGE);
#endif
		}
		LOG_INF("Local network ready, CCTV/bridge power-on grace: %u ms",
			(unsigned int)CONFIG_CAR_NETDEV_BOOT_GRACE_MS);
	}

	/* Probe every device on every cycle and report the REAL state. A device
	 * inside its own power-on grace window is reported offline when it
	 * really is offline, but the failure is not counted and therefore never
	 * triggers a power cycle (see netdev_probe_result()). */
	if (!cctv_power_off) {
		const int cctv_icmp_ret = netdev_icmp_probe(IP_ADDR_CCTV);

		if (cctv_icmp_ret != 0) {
			LOG_WRN_RATELIMIT("CCTV ICMP probe failed: %d",
					  cctv_icmp_ret);
		}

		if (cctv_icmp_ret == 0) {
			sys_health_event_report(CAR_HEALTH_EVENT_CCTV);
			netdev_probe_result(&cctv_guard, true);
			netdev_log_state(&cctv_guard, NETDEV_LOG_ONLINE);
		} else if (k_uptime_get() < cctv_guard.grace_until_ms) {
			netdev_probe_result(&cctv_guard, false);
			netdev_log_state(&cctv_guard,
					 NETDEV_LOG_OFFLINE_GRACE);
		} else {
			netdev_probe_result(&cctv_guard, false);
			netdev_log_state(&cctv_guard, NETDEV_LOG_OFFLINE);
		}
	}

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	if (!bridge_power_off) {
		const int bridge_icmp_ret = netdev_icmp_probe(IP_ADDR_BRIDGE);

		if (bridge_icmp_ret != 0) {
			LOG_WRN_RATELIMIT("Bridge ICMP probe failed: %d",
					  bridge_icmp_ret);
		}

		if (bridge_icmp_ret == 0) {
			sys_health_event_report(CAR_HEALTH_EVENT_BRIDGE);
			netdev_probe_result(&bridge_guard, true);
			netdev_log_state(&bridge_guard, NETDEV_LOG_ONLINE);
		} else if (k_uptime_get() < bridge_guard.grace_until_ms) {
			netdev_probe_result(&bridge_guard, false);
			netdev_log_state(&bridge_guard,
					 NETDEV_LOG_OFFLINE_GRACE);
		} else {
			netdev_probe_result(&bridge_guard, false);
			netdev_log_state(&bridge_guard, NETDEV_LOG_OFFLINE);
		}
	}
#endif
}

/* ------------------------------------------------------------------ */
/* Threads                                                             */
/* ------------------------------------------------------------------ */
static void sys_monitor_thread(void *a, void *b, void *c)
{
	(void)a; (void)b; (void)c;

	for (;;) {
		process_sys_monitor_logic();
		net_probe_logic();
		k_msleep(1000);
	}
}

static void power_control_thread(void *a, void *b, void *c)
{
	(void)a; (void)b; (void)c;

	laser_recovery_begin_wait(k_uptime_get());
	/* 12V_WQ is required by both the bridge and the Ethernet switch. */
	GPIO_WRITE(bridge_ct_gpio, 1);
	for (;;) {
		power_control_logic();
		k_msleep(1000);
	}
}

K_THREAD_STACK_DEFINE(sys_monitor_stack, 4096);
static struct k_thread sys_monitor_thread_obj;

K_THREAD_STACK_DEFINE(power_control_stack, 1024);
static struct k_thread power_control_thread_obj;

/*
 * Record which trolley variant this build belongs to and which external
 * modules it monitors. The offline log file name carries the same variant tag
 * (CONFIG_OFFLINE_LOG_FILE_PREFIX) so a log pulled from the field identifies
 * the product by itself.
 */
static void log_variant_banner(void)
{
#if defined(CONFIG_OFFLINE_LOG_SERVICE)
	const char *variant = CONFIG_OFFLINE_LOG_FILE_PREFIX;
#else
	const char *variant = "unknown";
#endif

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	(void)offline_log_event(OFFLINE_LOG_CAT_SYSTEM, OFFLINE_LOG_LEVEL_INF,
				"system variant=%s crane=flat-top "
				"monitored=bms,mppt,laser1,laser2,cctv,bridge",
				variant);
#else
	(void)offline_log_event(OFFLINE_LOG_CAT_SYSTEM, OFFLINE_LOG_LEVEL_INF,
				"system variant=%s crane=luffing-jib "
				"monitored=laser1,laser2,cctv,imu",
				variant);
#endif
}

void car_supervisor_start(void)
{
	log_variant_banner();

	k_thread_create(&sys_monitor_thread_obj, sys_monitor_stack,
			K_THREAD_STACK_SIZEOF(sys_monitor_stack),
			sys_monitor_thread, NULL, NULL, NULL,
			K_PRIO_PREEMPT(4), 0, K_NO_WAIT);
	k_thread_name_set(&sys_monitor_thread_obj, "SysMonitorTask");

	k_thread_create(&power_control_thread_obj, power_control_stack,
			K_THREAD_STACK_SIZEOF(power_control_stack),
			power_control_thread, NULL, NULL, NULL,
			K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	k_thread_name_set(&power_control_thread_obj, "PowerCtrlTask");
}
