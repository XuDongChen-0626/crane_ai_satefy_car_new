#ifndef MODBUS_RTU_MASTER_H
#define MODBUS_RTU_MASTER_H

#include <stdint.h>

#include "Modbus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Single Modbus RTU master on uart7, polling BMS (id 2) and MPPT (id 1). */
void init_modbus_master(void);

extern modbusHandler_t bms_mppt_master;
extern uint16_t modbus_master_buf[128];

#ifdef __cplusplus
}
#endif

#endif /* MODBUS_RTU_MASTER_H */

