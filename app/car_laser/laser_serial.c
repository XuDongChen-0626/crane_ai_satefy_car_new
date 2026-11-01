/*
 * Dedicated interrupt-driven UART service for the laser rangefinders.
 *
 * RX bytes are copied from the UART FIFO into a per-laser ring buffer in the
 * UART ISR. The polling thread consumes that ring through a fixed 8-byte
 * protocol parser. TX uses the UART interrupt driver with a small per-port
 * buffer so a poll request does not block the laser thread.
 */
#include "laser_serial.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/ring_buffer.h>

#define LASER_RX_RING_SIZE    256U
#define LASER_TX_BUFFER_SIZE  16U
#define LASER_FIFO_READ_CHUNK 16U

BUILD_ASSERT((LASER_RX_RING_SIZE & (LASER_RX_RING_SIZE - 1U)) == 0U,
	     "The Zephyr ring buffer size must be a power of two");

struct laser_serial_stats_atomic {
	atomic_t rx_bytes;
	atomic_t rx_overflow_bytes;
	atomic_t valid_frames;
	atomic_t checksum_errors;
	atomic_t uart_overrun_errors;
	atomic_t uart_parity_errors;
	atomic_t uart_framing_errors;
	atomic_t uart_noise_errors;
	atomic_t uart_break_errors;
	atomic_t invalid_bytes;
	atomic_t tx_bytes;
	atomic_t tx_busy_errors;
	atomic_t tx_fifo_errors;
};

struct laser_serial {
	const struct device *dev;
	const char *name;
	struct ring_buf rx_ring;
	uint8_t parser_frame[LASER_SERIAL_FRAME_SIZE];
	uint8_t parser_len;

	struct k_spinlock tx_lock;
	uint8_t tx_buffer[LASER_TX_BUFFER_SIZE];
	uint16_t tx_len;
	uint16_t tx_idx;
	bool tx_busy;
	bool ready;

	struct laser_serial_stats_atomic stats;
};

static uint8_t laser_rx_ring_data[LASER_SERIAL_COUNT][LASER_RX_RING_SIZE] __dtcm_noinit_section;

static struct laser_serial lasers[LASER_SERIAL_COUNT] = {
	[LASER_SERIAL_1] =
		{
			.dev = DEVICE_DT_GET(DT_NODELABEL(usart6)),
			.name = "laser_01",
		},
	[LASER_SERIAL_2] =
		{
			.dev = DEVICE_DT_GET(DT_NODELABEL(usart2)),
			.name = "laser_02",
		},
};

static inline void stats_inc(atomic_t *counter, uint32_t amount)
{
	(void)atomic_add(counter, amount);
}

static void laser_serial_record_uart_errors(struct laser_serial *serial)
{
	const int errors = uart_err_check(serial->dev);

	if (errors < 0) {
		return;
	}

	if ((errors & UART_ERROR_OVERRUN) != 0U) {
		stats_inc(&serial->stats.uart_overrun_errors, 1U);
	}
	if ((errors & UART_ERROR_PARITY) != 0U) {
		stats_inc(&serial->stats.uart_parity_errors, 1U);
	}
	if ((errors & UART_ERROR_FRAMING) != 0U) {
		stats_inc(&serial->stats.uart_framing_errors, 1U);
	}
	if ((errors & UART_ERROR_NOISE) != 0U) {
		stats_inc(&serial->stats.uart_noise_errors, 1U);
	}
	if ((errors & UART_BREAK) != 0U) {
		stats_inc(&serial->stats.uart_break_errors, 1U);
	}
}

static void laser_serial_rx_store(struct laser_serial *serial, const uint8_t *data, size_t len)
{
	const uint32_t accepted = ring_buf_put(&serial->rx_ring, data, len);

	stats_inc(&serial->stats.rx_bytes, accepted);
	if (accepted < len) {
		stats_inc(&serial->stats.rx_overflow_bytes, len - accepted);
	}
}

static void laser_serial_tx_pump_locked(struct laser_serial *serial)
{
	while (serial->tx_idx < serial->tx_len) {
		const int written = uart_fifo_fill(serial->dev, &serial->tx_buffer[serial->tx_idx],
						   serial->tx_len - serial->tx_idx);

		if (written < 0) {
			stats_inc(&serial->stats.tx_fifo_errors, 1U);
			serial->tx_busy = false;
			serial->tx_idx = 0U;
			serial->tx_len = 0U;
			uart_irq_tx_disable(serial->dev);
			return;
		}
		if (written == 0) {
			break;
		}

		serial->tx_idx += (uint16_t)written;
		stats_inc(&serial->stats.tx_bytes, written);
	}

	if (serial->tx_idx >= serial->tx_len) {
		serial->tx_busy = false;
		serial->tx_idx = 0U;
		serial->tx_len = 0U;
		uart_irq_tx_disable(serial->dev);
	}
}

static void laser_serial_irq_handler(const struct device *dev, void *user_data)
{
	struct laser_serial *serial = user_data;
	uint8_t chunk[LASER_FIFO_READ_CHUNK];
	int read;

	ARG_UNUSED(dev);

	if (serial == NULL) {
		return;
	}

	uart_irq_update(serial->dev);
	laser_serial_record_uart_errors(serial);

	if (uart_irq_rx_ready(serial->dev)) {
		while ((read = uart_fifo_read(serial->dev, chunk, sizeof(chunk))) > 0) {
			laser_serial_rx_store(serial, chunk, (size_t)read);
		}
	}

	if (uart_irq_tx_ready(serial->dev)) {
		const k_spinlock_key_t key = k_spin_lock(&serial->tx_lock);

		if (serial->tx_busy) {
			laser_serial_tx_pump_locked(serial);
		} else {
			uart_irq_tx_disable(serial->dev);
		}
		k_spin_unlock(&serial->tx_lock, key);
	}
}

static int laser_serial_parse_byte(struct laser_serial *serial, uint8_t byte,
				   uint8_t frame[LASER_SERIAL_FRAME_SIZE])
{
	static const uint8_t header[] = {0x55U, 0xAAU, 0x88U};

	if (serial->parser_len < sizeof(header)) {
		if (byte == header[serial->parser_len]) {
			serial->parser_frame[serial->parser_len++] = byte;
		} else if (byte == header[0]) {
			serial->parser_frame[0] = byte;
			serial->parser_len = 1U;
			stats_inc(&serial->stats.invalid_bytes, 1U);
		} else {
			serial->parser_len = 0U;
			stats_inc(&serial->stats.invalid_bytes, 1U);
		}
		return 0;
	}

	serial->parser_frame[serial->parser_len++] = byte;
	if (serial->parser_len < LASER_SERIAL_FRAME_SIZE) {
		return 0;
	}

	serial->parser_len = 0U;
	if ((uint8_t)(serial->parser_frame[0] + serial->parser_frame[1] + serial->parser_frame[2] +
		      serial->parser_frame[3] + serial->parser_frame[4] + serial->parser_frame[5] +
		      serial->parser_frame[6]) != serial->parser_frame[7]) {
		stats_inc(&serial->stats.checksum_errors, 1U);

		/* Retain a possible next header from inside the rejected frame so a
		 * following complete frame can still be decoded. */
		for (size_t offset = 1U; offset < LASER_SERIAL_FRAME_SIZE; offset++) {
			if (serial->parser_frame[offset] == header[0]) {
				const size_t suffix_len = LASER_SERIAL_FRAME_SIZE - offset;

				memmove(serial->parser_frame, &serial->parser_frame[offset],
					suffix_len);
				serial->parser_len = (uint8_t)suffix_len;
				break;
			}
		}
		return 0;
	}

	memcpy(frame, serial->parser_frame, LASER_SERIAL_FRAME_SIZE);
	stats_inc(&serial->stats.valid_frames, 1U);
	return 1;
}

static struct laser_serial *laser_serial_get(enum laser_serial_id id)
{
	if ((unsigned int)id >= LASER_SERIAL_COUNT) {
		return NULL;
	}

	return &lasers[id];
}

int laser_serial_init(void)
{
	int first_error = 0;

	for (size_t i = 0U; i < LASER_SERIAL_COUNT; i++) {
		struct laser_serial *serial = &lasers[i];
		int rc;

		if (serial->ready) {
			continue;
		}
		if (!device_is_ready(serial->dev)) {
			if (first_error == 0) {
				first_error = -ENODEV;
			}
			continue;
		}

		serial->parser_len = 0U;
		serial->tx_len = 0U;
		serial->tx_idx = 0U;
		serial->tx_busy = false;
		ring_buf_init(&serial->rx_ring, sizeof(laser_rx_ring_data[i]),
			      laser_rx_ring_data[i]);

		rc = uart_irq_callback_user_data_set(serial->dev, laser_serial_irq_handler, serial);
		if (rc != 0) {
			if (first_error == 0) {
				first_error = rc;
			}
			continue;
		}

		uart_irq_rx_enable(serial->dev);
		uart_irq_tx_disable(serial->dev);
		serial->ready = true;
	}

	return first_error;
}

int laser_serial_send(enum laser_serial_id id, const uint8_t *data, size_t len)
{
	struct laser_serial *serial = laser_serial_get(id);

	if ((serial == NULL) || (data == NULL) || (len == 0U)) {
		return -EINVAL;
	}
	if (!serial->ready) {
		return -ENODEV;
	}
	if (len > sizeof(serial->tx_buffer)) {
		return -EMSGSIZE;
	}

	const k_spinlock_key_t key = k_spin_lock(&serial->tx_lock);

	if (serial->tx_busy) {
		stats_inc(&serial->stats.tx_busy_errors, 1U);
		k_spin_unlock(&serial->tx_lock, key);
		return -EBUSY;
	}

	memcpy(serial->tx_buffer, data, len);
	serial->tx_len = (uint16_t)len;
	serial->tx_idx = 0U;
	serial->tx_busy = true;
	uart_irq_tx_enable(serial->dev);
	laser_serial_tx_pump_locked(serial);
	k_spin_unlock(&serial->tx_lock, key);
	return 0;
}

int laser_serial_read_frame(enum laser_serial_id id, uint8_t frame[LASER_SERIAL_FRAME_SIZE])
{
	struct laser_serial *serial = laser_serial_get(id);
	uint8_t byte;
	bool found = false;

	if ((serial == NULL) || (frame == NULL)) {
		return -EINVAL;
	}
	if (!serial->ready) {
		return -ENODEV;
	}

	while (ring_buf_get(&serial->rx_ring, &byte, 1U) == 1U) {
		if (laser_serial_parse_byte(serial, byte, frame) != 0) {
			found = true;
		}
	}

	return found ? 1 : 0;
}

void laser_serial_get_stats(enum laser_serial_id id, struct laser_serial_stats *stats)
{
	struct laser_serial *serial = laser_serial_get(id);

	if ((serial == NULL) || (stats == NULL)) {
		return;
	}

	stats->rx_bytes = (uint32_t)atomic_get(&serial->stats.rx_bytes);
	stats->rx_overflow_bytes = (uint32_t)atomic_get(&serial->stats.rx_overflow_bytes);
	stats->valid_frames = (uint32_t)atomic_get(&serial->stats.valid_frames);
	stats->checksum_errors = (uint32_t)atomic_get(&serial->stats.checksum_errors);
	stats->uart_overrun_errors = (uint32_t)atomic_get(&serial->stats.uart_overrun_errors);
	stats->uart_parity_errors = (uint32_t)atomic_get(&serial->stats.uart_parity_errors);
	stats->uart_framing_errors = (uint32_t)atomic_get(&serial->stats.uart_framing_errors);
	stats->uart_noise_errors = (uint32_t)atomic_get(&serial->stats.uart_noise_errors);
	stats->uart_break_errors = (uint32_t)atomic_get(&serial->stats.uart_break_errors);
	stats->invalid_bytes = (uint32_t)atomic_get(&serial->stats.invalid_bytes);
	stats->tx_bytes = (uint32_t)atomic_get(&serial->stats.tx_bytes);
	stats->tx_busy_errors = (uint32_t)atomic_get(&serial->stats.tx_busy_errors);
	stats->tx_fifo_errors = (uint32_t)atomic_get(&serial->stats.tx_fifo_errors);
}

const char *laser_serial_name(enum laser_serial_id id)
{
	struct laser_serial *serial = laser_serial_get(id);

	return serial != NULL ? serial->name : "invalid";
}
