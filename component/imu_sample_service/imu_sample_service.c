/*
 * imu_sample_service.c - periodic IMU sampler with latest-value cache.
 *
 * Ported from craner_cv3d_gimbal. cv3d-specific PTP timestamping and power
 * manager integration are intentionally omitted; this build samples whenever
 * the service thread runs.
 */

#include "imu_sample_service.h"
#include "imu_backend.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(imu_sample_service, CONFIG_LOG_DEFAULT_LEVEL);

#define IMU_SAMPLE_HANDLER_MAX 4
#define IMU_DEG_SCALE_MDEG 180000LL
#define IMU_RAW_FULL_SCALE 32768LL

/*
 * While the IMU link is down every poll fails, and each failed poll also makes
 * the Modbus core print "Client wait-for-RX timeout" at warning level. Two
 * things keep an unpowered/miswired IMU from flooding the console:
 *   - the poll interval backs off on consecutive failures
 *     (50 -> 100 -> ... -> IMU_SAMPLE_ERROR_BACKOFF_MAX_MS), and a recovered
 *     link is picked up within that cap;
 *   - offline reports are throttled to one line per
 *     CONFIG_IMU_SAMPLE_LOG_THROTTLE_MS. The first failure of a streak and the
 *     recovery are always logged.
 */
#define IMU_SAMPLE_ERROR_BACKOFF_MAX_MS 1000U
#define IMU_SAMPLE_ERROR_BACKOFF_SHIFT_MAX 5U

struct imu_sample_handler_entry {
	imu_sample_handler_t handler;
	void *user_data;
};

static struct imu_sample latest_sample;
static struct imu_sample_stats latest_stats;
static uint64_t success_total_time_us;
static struct k_spinlock latest_lock;
static struct imu_sample_handler_entry sample_handlers[IMU_SAMPLE_HANDLER_MAX];
K_MUTEX_DEFINE(sample_handler_lock);

static int32_t imu_raw_to_mdeg(int16_t raw)
{
	return (int32_t)(((int64_t)raw * IMU_DEG_SCALE_MDEG) /
			 IMU_RAW_FULL_SCALE);
}

static uint32_t imu_sample_sleep_ms(uint32_t error_streak)
{
	uint32_t period_ms = (uint32_t)CONFIG_IMU_SAMPLE_PERIOD_MS;
	uint32_t shift = MIN(error_streak,
			     (uint32_t)IMU_SAMPLE_ERROR_BACKOFF_SHIFT_MAX);
	uint32_t sleep_ms = period_ms << shift;

	return MIN(sleep_ms, (uint32_t)IMU_SAMPLE_ERROR_BACKOFF_MAX_MS);
}

/* Earliest uptime at which the next "still offline" line may be printed. */
static int64_t imu_offline_log_next_ms;

/*
 * Throttled offline report: only the sample thread calls this, so the timestamp
 * needs no locking.
 */
static void imu_sample_log_offline(int error, uint32_t consecutive_errors)
{
	int64_t now = k_uptime_get();

	if (now < imu_offline_log_next_ms) {
		return;
	}

	if (consecutive_errors <= 1U) {
		LOG_WRN("IMU offline: last error %d", error);
	} else {
		LOG_WRN("IMU still offline: %u consecutive errors, "
			"last error %d",
			consecutive_errors, error);
	}

	imu_offline_log_next_ms = now + CONFIG_IMU_SAMPLE_LOG_THROTTLE_MS;
}

static void imu_sample_log_recovered(uint32_t consecutive_errors)
{
	if (consecutive_errors == 0U) {
		return;
	}

	/* Let the next failure be reported immediately again. */
	imu_offline_log_next_ms = 0;

	LOG_INF("IMU online again after %u failed polls", consecutive_errors);
}

static void imu_sample_dispatch_latest(void)
{
	struct imu_sample sample;
	struct imu_sample_handler_entry handlers[IMU_SAMPLE_HANDLER_MAX];
	size_t handler_count = 0;

	if (!imu_sample_service_get_latest(&sample)) {
		return;
	}

	k_mutex_lock(&sample_handler_lock, K_FOREVER);
	for (size_t i = 0; i < ARRAY_SIZE(sample_handlers); i++) {
		if (sample_handlers[i].handler != NULL) {
			handlers[handler_count++] = sample_handlers[i];
		}
	}
	k_mutex_unlock(&sample_handler_lock);

	for (size_t i = 0; i < handler_count; i++) {
		handlers[i].handler(&sample, handlers[i].user_data);
	}
}

static void imu_sample_update_success(const struct imu_backend_sample *backend,
				      uint32_t read_duration_us)
{
	k_spinlock_key_t key;
	uint32_t next_success_count;
	int32_t roll_mdeg;
	int32_t pitch_mdeg;

	roll_mdeg = imu_raw_to_mdeg(backend->roll_raw);
	pitch_mdeg = imu_raw_to_mdeg(backend->pitch_raw);

	key = k_spin_lock(&latest_lock);
	next_success_count = latest_stats.success_count + 1U;
	success_total_time_us += read_duration_us;

	latest_sample.online = true;
	latest_sample.seq++;
	latest_sample.status = IMU_SAMPLE_STATUS_ONLINE;
	latest_sample.roll_raw = backend->roll_raw;
	latest_sample.pitch_raw = backend->pitch_raw;
	latest_sample.roll_mdeg = roll_mdeg;
	latest_sample.pitch_mdeg = pitch_mdeg;
	latest_sample.roll_deg = (float)roll_mdeg / 1000.0f;
	latest_sample.pitch_deg = (float)pitch_mdeg / 1000.0f;
	latest_sample.sample_uptime_ms = k_uptime_get();
	latest_sample.read_duration_us = read_duration_us;
	latest_sample.last_error = 0;

	latest_stats.success_count = next_success_count;
	latest_stats.consecutive_error_count = 0;
	latest_stats.last_error = 0;
	latest_stats.last_success_uptime_ms = latest_sample.sample_uptime_ms;
	latest_stats.success_avg_time_us =
		(uint32_t)(success_total_time_us / next_success_count);
	if (read_duration_us > latest_stats.success_max_time_us) {
		latest_stats.success_max_time_us = read_duration_us;
	}
	k_spin_unlock(&latest_lock, key);

	imu_sample_dispatch_latest();
}

static void imu_sample_update_error(int error)
{
	k_spinlock_key_t key;

	key = k_spin_lock(&latest_lock);
	latest_sample.online = false;
	latest_sample.status &= ~IMU_SAMPLE_STATUS_ONLINE;
	latest_sample.last_error = error;
	latest_stats.error_count++;
	latest_stats.consecutive_error_count++;
	latest_stats.last_error = error;
	k_spin_unlock(&latest_lock, key);

	imu_sample_dispatch_latest();
}

bool imu_sample_service_get_latest(struct imu_sample *sample)
{
	k_spinlock_key_t key;

	if (sample == NULL) {
		return false;
	}
	key = k_spin_lock(&latest_lock);
	*sample = latest_sample;
	k_spin_unlock(&latest_lock, key);
	return true;
}

int imu_sample_service_get_stats(struct imu_sample_stats *stats)
{
	k_spinlock_key_t key;

	if (stats == NULL) {
		return -EINVAL;
	}
	key = k_spin_lock(&latest_lock);
	*stats = latest_stats;
	k_spin_unlock(&latest_lock, key);
	return 0;
}

const char *imu_sample_service_backend_name(void)
{
	return imu_backend_name();
}

int imu_sample_service_register_handler(imu_sample_handler_t handler,
					void *user_data)
{
	if (handler == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&sample_handler_lock, K_FOREVER);
	for (size_t i = 0; i < ARRAY_SIZE(sample_handlers); i++) {
		if (sample_handlers[i].handler == NULL) {
			sample_handlers[i].handler = handler;
			sample_handlers[i].user_data = user_data;
			k_mutex_unlock(&sample_handler_lock);
			return 0;
		}
	}
	k_mutex_unlock(&sample_handler_lock);
	return -ENOMEM;
}

static void imu_sample_service_thread(void *arg1, void *arg2, void *arg3)
{
	bool backend_ready = false;
	uint32_t consecutive_errors = 0U;

	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	k_thread_name_set(k_current_get(), "imu_sample");

	while (true) {
		struct imu_backend_sample backend_sample;
		uint32_t start_cycles;
		uint32_t elapsed_cycles;
		uint32_t read_duration_us;
		int ret;

		if (!backend_ready) {
			ret = imu_backend_init();
			if (ret != 0) {
				imu_sample_update_error(ret);
				consecutive_errors++;
				imu_sample_log_offline(ret, consecutive_errors);
				k_sleep(K_MSEC(
					imu_sample_sleep_ms(consecutive_errors)));
				continue;
			}
			backend_ready = true;
			consecutive_errors = 0U;
			LOG_INF("IMU sample service started: backend=%s "
				"period=%u ms",
				imu_sample_service_backend_name(),
				CONFIG_IMU_SAMPLE_PERIOD_MS);
		}

		start_cycles = k_cycle_get_32();
		ret = imu_backend_fetch(&backend_sample);
		elapsed_cycles = k_cycle_get_32() - start_cycles;
		read_duration_us =
			(uint32_t)k_cyc_to_us_floor64(elapsed_cycles);

		if (ret == 0) {
			imu_sample_log_recovered(consecutive_errors);
			consecutive_errors = 0U;
			imu_sample_update_success(&backend_sample,
						  read_duration_us);
		} else {
			imu_sample_update_error(ret);
			consecutive_errors++;
			imu_sample_log_offline(ret, consecutive_errors);
			if (ret == -ENODEV) {
				backend_ready = false;
			}
		}

		k_sleep(K_MSEC(imu_sample_sleep_ms(consecutive_errors)));
	}
}

int imu_sample_service_shell_status(const struct shell *shell,
				    size_t argc, char **argv)
{
	struct imu_sample sample;
	struct imu_sample_stats stats;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	(void)imu_sample_service_get_latest(&sample);
	(void)imu_sample_service_get_stats(&stats);

	shell_print(shell, "backend: %s", imu_sample_service_backend_name());
	shell_print(shell, "online: %s", sample.online ? "true" : "false");
	shell_print(shell, "seq: %u", sample.seq);
	shell_print(shell, "last_error: %d", sample.last_error);
	shell_print(shell, "consecutive_error_count: %u",
		    stats.consecutive_error_count);
	return 0;
}

int imu_sample_service_shell_sample(const struct shell *shell,
				    size_t argc, char **argv)
{
	struct imu_sample sample;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	(void)imu_sample_service_get_latest(&sample);
	shell_print(shell, "online: %s", sample.online ? "true" : "false");
	shell_print(shell, "seq: %u", sample.seq);
	shell_print(shell, "roll_raw: %d", sample.roll_raw);
	shell_print(shell, "pitch_raw: %d", sample.pitch_raw);
	shell_print(shell, "roll_mdeg: %d", sample.roll_mdeg);
	shell_print(shell, "pitch_mdeg: %d", sample.pitch_mdeg);
	shell_print(shell, "roll_deg: %.3f", (double)sample.roll_deg);
	shell_print(shell, "pitch_deg: %.3f", (double)sample.pitch_deg);
	shell_print(shell, "sample_uptime_ms: %lld",
		    (long long)sample.sample_uptime_ms);
	shell_print(shell, "read_duration_us: %u", sample.read_duration_us);
	shell_print(shell, "last_error: %d", sample.last_error);
	return 0;
}

int imu_sample_service_shell_stats(const struct shell *shell,
				   size_t argc, char **argv)
{
	struct imu_sample_stats stats;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	(void)imu_sample_service_get_stats(&stats);
	shell_print(shell, "success_count: %u", stats.success_count);
	shell_print(shell, "error_count: %u", stats.error_count);
	shell_print(shell, "consecutive_error_count: %u",
		    stats.consecutive_error_count);
	shell_print(shell, "last_error: %d", stats.last_error);
	shell_print(shell, "last_success_uptime_ms: %lld",
		    (long long)stats.last_success_uptime_ms);
	shell_print(shell, "success_avg_time_us: %u",
		    stats.success_avg_time_us);
	shell_print(shell, "success_max_time_us: %u",
		    stats.success_max_time_us);
	return 0;
}

/*
 * Bring-up aid: run this right after a "Client wait-for-RX timeout" and it
 * shows whether the poll actually pulled bytes out of the UART.
 *   uart_err = none + dir_pin_raw = 0 (receive)
 *       -> nothing reached the UART: check the transceiver RO -> (isolator) ->
 *          MCU RX path and the field wiring.
 *   uart_err = overrun
 *       -> bytes arrived but the driver did not read them (RX not enabled or
 *          drained in time).
 *   uart_err = framing / noise
 *       -> bytes arrived with the wrong shape: baud/stop-bit mismatch or an
 *          inverted or held RX line.
 */
int imu_sample_service_shell_diag(const struct shell *shell,
				  size_t argc, char **argv)
{
	struct imu_sample sample;
	struct imu_sample_stats stats;
	uint32_t err;
	int de;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	(void)imu_sample_service_get_latest(&sample);
	(void)imu_sample_service_get_stats(&stats);

	err = imu_backend_uart_err();
	de = imu_backend_dir_pin_raw();

	shell_print(shell, "backend: %s", imu_sample_service_backend_name());
	if (err == 0U) {
		shell_print(shell, "uart_err: none");
	} else {
		shell_print(shell, "uart_err: 0x%08x%s%s%s%s", err,
			    (err & UART_ERROR_OVERRUN) ? " overrun" : "",
			    (err & UART_ERROR_PARITY) ? " parity" : "",
			    (err & UART_ERROR_FRAMING) ? " framing" : "",
			    (err & UART_ERROR_NOISE) ? " noise" : "");
	}
	shell_print(shell, "dir_pin_raw: %d (%s)", de,
		    de == 1 ? "transmit" : (de == 0 ? "receive" : "n/a"));
	shell_print(shell, "online: %s seq: %u last_error: %d",
		    sample.online ? "true" : "false", sample.seq,
		    sample.last_error);
	shell_print(shell, "consecutive_error_count: %u",
		    stats.consecutive_error_count);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(imu_cmds,
	SHELL_CMD(sample, NULL, "Show latest IMU sample.",
		  imu_sample_service_shell_sample),
	SHELL_CMD(stats, NULL, "Show IMU sample statistics.",
		  imu_sample_service_shell_stats),
	SHELL_CMD(status, NULL, "Show IMU sample service status.",
		  imu_sample_service_shell_status),
	SHELL_CMD(diag, NULL,
		  "Bring-up diagnostics: UART error flags + RS485 direction pin.",
		  imu_sample_service_shell_diag),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(imu, &imu_cmds, "IMU sample service commands.", NULL);

K_THREAD_DEFINE(imu_sample_service_thread_id,
		CONFIG_IMU_SAMPLE_THREAD_STACK_SIZE,
		imu_sample_service_thread,
		NULL, NULL, NULL,
		CONFIG_IMU_SAMPLE_THREAD_PRIORITY,
		0, 0);
