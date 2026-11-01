#ifndef MODBUS_RTU_MASTER_H
#define MODBUS_RTU_MASTER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Zephyr Modbus RTU client shared by BMS (unit 2) and MPPT (unit 1)
 * on uart7.
 */
int init_modbus_master(void);
int bms_modbus_read_holding_reg(uint16_t reg_addr, uint16_t *value);
int mppt_modbus_read_input_reg(uint16_t reg_addr, uint16_t *value);

#ifdef __cplusplus
}
#endif

#endif /* MODBUS_RTU_MASTER_H */

