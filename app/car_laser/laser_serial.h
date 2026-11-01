/*
 * Dedicated UART transport for the two SFA1000A laser rangefinders.
 */
#ifndef CAR_LASER_SERIAL_H
#define CAR_LASER_SERIAL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LASER_SERIAL_FRAME_SIZE 8U

enum laser_serial_id {
	LASER_SERIAL_1 = 0,
	LASER_SERIAL_2,
	LASER_SERIAL_COUNT,
};

struct laser_serial_stats {
	uint32_t rx_bytes;
	uint32_t rx_overflow_bytes;
	uint32_t valid_frames;
	uint32_t checksum_errors;
	uint32_t uart_overrun_errors;
	uint32_t uart_parity_errors;
	uint32_t uart_framing_errors;
	uint32_t uart_noise_errors;
	uint32_t uart_break_errors;
	uint32_t invalid_bytes;
	uint32_t tx_bytes;
	uint32_t tx_busy_errors;
	uint32_t tx_fifo_errors;
};

int laser_serial_init(void);
int laser_serial_send(enum laser_serial_id id, const uint8_t *data, size_t len);
int laser_serial_read_frame(enum laser_serial_id id, uint8_t frame[LASER_SERIAL_FRAME_SIZE]);
void laser_serial_get_stats(enum laser_serial_id id, struct laser_serial_stats *stats);
const char *laser_serial_name(enum laser_serial_id id);

#ifdef __cplusplus
}
#endif

#endif /* CAR_LASER_SERIAL_H */
