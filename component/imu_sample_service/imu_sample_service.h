/*
 * imu_sample_service.h - IMU sampling service (WIT-SINAT Modbus RTU).
 *
 * Ported from craner_cv3d_gimbal's imu_sample_service. The cv3d-specific
 * PTP timestamping and power-manager channel gating were removed; the
 * service simply samples while the board is running.
 */

#ifndef IMU_SAMPLE_SERVICE_H_
#define IMU_SAMPLE_SERVICE_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

struct shell;

enum imu_sample_status {
	IMU_SAMPLE_STATUS_ONLINE = BIT(0),
};

struct imu_sample {
	bool online;
	uint32_t seq;
	uint32_t status;
	int16_t roll_raw;
	int16_t pitch_raw;
	int32_t roll_mdeg;
	int32_t pitch_mdeg;
	float roll_deg;
	float pitch_deg;
	int64_t sample_uptime_ms;
	uint32_t read_duration_us;
	int last_error;
};

struct imu_sample_stats {
	uint32_t success_count;
	uint32_t error_count;
	uint32_t consecutive_error_count;
	int last_error;
	int64_t last_success_uptime_ms;
	uint32_t success_avg_time_us;
	uint32_t success_max_time_us;
};

typedef void (*imu_sample_handler_t)(const struct imu_sample *sample,
				     void *user_data);

bool imu_sample_service_get_latest(struct imu_sample *sample);
int imu_sample_service_get_stats(struct imu_sample_stats *stats);
const char *imu_sample_service_backend_name(void);
int imu_sample_service_register_handler(imu_sample_handler_t handler,
					void *user_data);

int imu_sample_service_shell_status(const struct shell *shell,
				    size_t argc, char **argv);
int imu_sample_service_shell_sample(const struct shell *shell,
				    size_t argc, char **argv);
int imu_sample_service_shell_stats(const struct shell *shell,
				   size_t argc, char **argv);

#endif /* IMU_SAMPLE_SERVICE_H_ */
