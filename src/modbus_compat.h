/*
 * modbus_compat.h - small compatibility layer.
 *
 * The original application code talked to a hand-written register array
 * (mb_set/get_*_by_address). The refactored project uses the reusable
 * modbus_data_model module, which keeps the same Modbus address space.
 */
#ifndef MODBUS_COMPAT_H
#define MODBUS_COMPAT_H

#include <stdint.h>
#include <stdbool.h>

#include <zephyr/kernel.h>

#include "modbus_data_model.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline int mb_set_holding_reg_by_address(uint16_t address, uint16_t value)
{
	return modbus_data_model_write_holding(address, value);
}

static inline int mb_get_holding_reg_by_address(uint16_t address, uint16_t *value)
{
	if (value == NULL) {
		return -EINVAL;
	}
	return modbus_data_model_read_holding(address, value);
}

static inline int mb_set_input_reg_by_address(uint16_t address, uint16_t value)
{
	return modbus_data_model_write_input(address, value);
}

static inline int mb_get_input_reg_by_address(uint16_t address, uint16_t *value)
{
	if (value == NULL) {
		return -EINVAL;
	}
	return modbus_data_model_read_input(address, value);
}

static inline int mb_set_coil_reg_by_address(uint16_t address, uint8_t value)
{
	return modbus_data_model_write_coil(address, value != 0U);
}

static inline int mb_get_coil_reg_by_address(uint16_t address, uint8_t *value)
{
	bool coil;
	int err;

	if (value == NULL) {
		return -EINVAL;
	}

	err = modbus_data_model_read_coil(address, &coil);
	if (err == 0) {
		*value = coil ? 1U : 0U;
	}
	return err;
}

#ifdef __cplusplus
}
#endif

#endif /* MODBUS_COMPAT_H */

