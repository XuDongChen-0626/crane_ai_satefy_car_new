/*
 * Shell diagnostics for the dedicated laser UART service.
 */
#include "laser_serial.h"

#include <zephyr/shell/shell.h>

static int cmd_laser_status(const struct shell *shell, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	for (int id = 0; id < LASER_SERIAL_COUNT; id++) {
		struct laser_serial_stats stats;

		laser_serial_get_stats((enum laser_serial_id)id, &stats);
		shell_print(shell, "%s:", laser_serial_name((enum laser_serial_id)id));
		shell_print(shell, "  rx=%u valid=%u checksum=%u invalid=%u overflow=%u",
			    stats.rx_bytes, stats.valid_frames, stats.checksum_errors,
			    stats.invalid_bytes, stats.rx_overflow_bytes);
		shell_print(shell,
			    "  uart: overrun=%u parity=%u framing=%u noise=%u "
			    "break=%u",
			    stats.uart_overrun_errors, stats.uart_parity_errors,
			    stats.uart_framing_errors, stats.uart_noise_errors,
			    stats.uart_break_errors);
		shell_print(shell, "  tx=%u busy=%u fifo=%u", stats.tx_bytes, stats.tx_busy_errors,
			    stats.tx_fifo_errors);
	}

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(laser_cmds,
			       SHELL_CMD(status, NULL,
					 "Show laser UART error and overflow counters.",
					 cmd_laser_status),
			       SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(laser, &laser_cmds, "Laser rangefinder commands.", NULL);
