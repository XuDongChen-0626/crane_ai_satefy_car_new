/*
 * imu_backend.h - IMU backend interface (one backend per IMU transport).
 */

#ifndef IMU_BACKEND_H_
#define IMU_BACKEND_H_

#include <stdint.h>

struct imu_backend_sample {
	int16_t roll_raw;
	int16_t pitch_raw;
};

const char *imu_backend_name(void);
int imu_backend_init(void);
int imu_backend_fetch(struct imu_backend_sample *sample);

/*
 * Bring-up diagnostics (used by the "imu diag" shell command).
 *
 * imu_backend_uart_err() returns the UART error flags latched since the last
 * call and clears them (see UART_ERROR_* in <zephyr/drivers/uart.h>); a
 * non-zero value after a failed poll tells whether bytes actually reached the
 * UART and how they looked:
 *   - OVERRUN  : bytes arrived while the driver was not reading them
 *   - FRAMING  : wrong baud/stop bits, or an inverted/held line
 *   - NOISE    : line quality / level problem
 * imu_backend_dir_pin_raw() returns the physical level of the RS485 direction
 * pin (high = transmit, low = receive), or a negative errno.
 */
uint32_t imu_backend_uart_err(void);
int imu_backend_dir_pin_raw(void);

#endif /* IMU_BACKEND_H_ */
