/*
 * system_def.h - shared definitions for the crane AI safety car.
 *
 * Register addresses and semantics are kept identical to the original
 * CubeMX firmware (crane_ai_satefy_car) so that existing Modbus TCP
 * hosts keep working.
 */
#ifndef SYSTEM_DEF_H
#define SYSTEM_DEF_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Logging: use Zephyr LOG_*; every translation unit registers itself */
/* with LOG_MODULE_REGISTER().                                        */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Register map sizes (same as the old database)                       */
/* ------------------------------------------------------------------ */
#define APP_HOLDING_SIZE 50U
#define APP_INPUT_SIZE   50U
#define APP_COIL_SIZE    40U

/* ------------------ Input registers (FC04, read only) -------------- */
#define INPUT_REG_HARDWARE_VERSION_HIGH  0U
#define INPUT_REG_HARDWARE_VERSION_LOW   1U
#define INPUT_REG_SOFTWARE_VERSION_HIGH  2U
#define INPUT_REG_SOFTWARE_VERSION_LOW   3U
#define INPUT_REG_SYSTEM_COMPILE_TIME_H  4U  /* MMDD (decimal) */
#define INPUT_REG_SYSTEM_COMPILE_TIME_L  5U  /* HHMM (decimal) */
#define INPUT_REG_CRANE_TYPE             6U  /* 1 flat-top / 2 luffing */
/* Current Beijing time display (input/read-only for the host):
 * I7 = year, I8 = (month<<8)|day, I9 = (hour<<8)|minute. */
#define INPUT_REG_RTC_YEAR               7U
#define INPUT_REG_RTC_MONTH_DAY          8U
#define INPUT_REG_RTC_TIME_HHMM          9U

#define HARDWARE_VERSION_MAJOR  3
#define HARDWARE_VERSION_MINOR  0
#define HARDWARE_VERSION_PATCH  0

#define INPUT_REG_BMS_BATTERY              17U
#define INPUT_REG_BMS_REMAIN_DISCHARGE_TIME 18U
#define INPUT_REG_BMS_REMAIN_CHARGE_TIME   19U
#define INPUT_REG_BMS_TOTAL_VOLTAGE        20U
#define INPUT_REG_BMS_TOTAL_CURRENT        21U

#define INPUT_REG_MPPT_PV_VOLTAGE      22U
#define INPUT_REG_MPPT_PV_CURRENT      23U
#define INPUT_REG_MPPT_LOAD_VOLTAGE    24U
#define INPUT_REG_MPPT_CHARGE_STATUS   25U

#define INPUT_REG_LASER_01_DISTANCE    32U
#define INPUT_REG_LASER_02_DISTANCE    33U

/* IMU roll/pitch angles, int32 millidegree split into two 16-bit words.
 * Kept free in the dense 0..49 input map; format follows craner_cv3d_gimbal. */
#define INPUT_REG_IMU_ROLL_HIGH        34U
#define INPUT_REG_IMU_ROLL_LOW         35U
#define INPUT_REG_IMU_PITCH_HIGH       36U
#define INPUT_REG_IMU_PITCH_LOW        37U

/* --------------------------------------------------------------- */
/* Offline sentinels                                              */
/*                                                                */
/* Every monitored module has its own sentinel macro: the value    */
/* ranges differ (percent / status word / int32 angle), so sharing */
/* one macro would make it easy to write an in-range value that    */
/* the host cannot tell apart from a real measurement.             */
/* --------------------------------------------------------------- */

/* BMS battery level (0..100): 0xFFFF is far outside the range. */
#define BMS_INPUT_OFFLINE_SENTINEL      0xFFFFU

/* MPPT charge status word: no documented status maps to 0xFFFF. */
#define MPPT_INPUT_OFFLINE_SENTINEL     0xFFFFU

/* IMU roll/pitch are int32 millidegree split into two words. The sentinel is
 * INT32_MIN (0x8000_0000 = -2147483.648 deg), which is way outside the
 * +/-180 deg measurement range, so even a host that only range-checks the
 * int32 value sees an invalid angle (and the raw words 0x8000/0x0000 are
 * equally recognisable). */
#define IMU_OFFLINE_SENTINEL_HIGH       0x8000U
#define IMU_OFFLINE_SENTINEL_LOW        0x0000U

/* ------------------ Holding registers (FC03/06/16) ------------------ */
#define HOLDING_REG_RTC_TIME        3U
#define HOLDING_REG_POWER_ON_TIME   4U
#define HOLDING_REG_POWER_OFF_TIME  5U
#define HOLDING_REG_SYSTEM_STATUS   6U

/* RTC date/time calibration (host writes in Beijing local time).
 * H1 = year, H2 = (month << 8) | day, H3 = (hour << 8) | minute.
 * H1..H3 can be written together with a single Modbus FC16 frame. */
#define HOLDING_REG_RTC_YEAR        1U
#define HOLDING_REG_RTC_MONTH_DAY   2U

#define POWER_OFF_DEFAULT ((19U << 8) | 0U)  /* 19:00 */
#define POWER_ON_DEFAULT  ((7U << 8) | 0U)   /* 07:00 */

/* ------------------ Coils (FC01/05/15) ----------------------------- */
#define COIL_REG_CMD_REBOOT           0U
#define COIL_REG_CMD_LASER_EN         3U
/* Flat-top only: 1 = temporary off; restored and cleared after 30 s. */
#define COIL_REG_CMD_BRIDGE_EN        5U
#define COIL_REG_CMD_IS_ENTRY_STANDBY 6U
#define COIL_REG_IS_ENTRY_SLEEP_CMD   8U
/* CCTV has its own rail on the V3 main board (12V_CCTV / PF5_CCTV_CT). */
#define COIL_REG_CMD_CCTV_EN          9U
/* Coils 4 (4G power) and 7 (power save) are not used by this product and are
 * no longer registered - the numbers are skipped on purpose so every other
 * coil keeps its host-facing address (see docs/Modbus寄存器定义.md). */

#define COIL_REG_STATUS_LASER  18U
#define COIL_REG_BMS_IS_CHARGING      21U
/* Status coils 19 (4G) and 20 (power save) are not registered either. */
#define COIL_REG_ERR_STATUS_BRIDGE    22U
#define COIL_REG_BMS_IS_READABLE      23U
#define COIL_REG_MPPT_IS_READABLE     24U
#define COIL_REG_LASER_01_IS_READABLE 25U
#define COIL_REG_LASER_02_IS_READABLE 26U
#define COIL_REG_ERR_STATUS_CCTV      27U
#define COIL_REG_IS_IN_SLEEP_STATUS   28U
#define COIL_REG_STATUS_BRIDGE        29U
/* IMU (luffing-jib trolley only). Same convention as the other readable
 * flags: 1 = the module did not answer in time (not readable / error). */
#define COIL_REG_IMU_IS_READABLE      30U
/* CCTV power status, same polarity convention as the other rails: 0 = on. */
#define COIL_REG_STATUS_CCTV          31U

/* ------------------------------------------------------------------ */
/* Crane type                                                          */
/* ------------------------------------------------------------------ */
#define CRANE_TYPE_FLAT_TOP  1
#define CRANE_TYPE_LUFFING   2

/* Variant tag used in log lines and banners (matches the offline log file
 * name prefix, CONFIG_OFFLINE_LOG_FILE_PREFIX). */
#if defined(CONFIG_CAR_CRANE_TYPE_LUFFING_JIB)
#define CAR_CRANE_TYPE_NAME "luffing-jib"
#else
#define CAR_CRANE_TYPE_NAME "flat-top"
#endif

/* ------------------------------------------------------------------ */
/* BMS / MPPT Modbus RTU master                                        */
/* ------------------------------------------------------------------ */
#define SLAVE_BMS_ID  2
#define SLAVE_MPPT_ID 1

#define REG_BATTERY_LEVEL        0x0000
#define REG_TOTAL_CURRENT        0x0001
#define REG_TOTAL_VOLTAGE        0x0002
#define REG_REMAIN_DISCHARGE     0x0007
#define REG_REMAIN_CHARGE        0x0008

#define REG_MPPT_PV_VOLTAGE      0x3100
#define REG_MPPT_PV_CURRENT      0x3101
#define REG_MPPT_LOAD_VOLTAGE    0x310C
#define REG_MPPT_LOAD_CURRENT    0x310D
#define REG_MPPT_DEVICE_STATUS   0x3201

#define BMS_SAMPLE_BUFFER_SIZE   30U
#define BMS_SAMPLE_VALID_COUNT   20U

/* ------------------------------------------------------------------ */
/* RTC / standby                                                       */
/* ------------------------------------------------------------------ */
#define TIMEZONE_OFFSET_BEIJING 8

/* ------------------------------------------------------------------ */
/* Network probe targets (same as the old firmware)                    */
/* ------------------------------------------------------------------ */
#define IP_ADDR_CCTV   "192.168.61.52"
#define IP_ADDR_BRIDGE "192.168.61.62"
#define CCTV_PORT      80
#define BRIDGE_PORT    80
#define PING_TIMEOUT_MS 1500U

/* ------------------------------------------------------------------ */
/* Global runtime flags (defined in src/car_task.c)                    */
/* ------------------------------------------------------------------ */
extern volatile uint8_t is_power_sleep_flag; /* 1 = sleep mode active */
extern volatile uint8_t is_ota_updating;     /* 1 = OTA in progress */
extern uint16_t car_main_status;             /* 1 normal / 2 sleep / 3 error */

#ifdef __cplusplus
}
#endif

#endif /* SYSTEM_DEF_H */
