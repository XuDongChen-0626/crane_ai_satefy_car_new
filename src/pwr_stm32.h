/*
 * pwr_stm32.h - standby / wakeup helpers (port of the PWR HAL usage in gps_app.c)
 */
#ifndef PWR_STM32_H
#define PWR_STM32_H

#ifdef __cplusplus
extern "C" {
#endif

/* 1 if the system woke up from standby, 0 otherwise */
int pwr_wakeup_from_standby(void);
void pwr_clear_standby_flag(void);
void pwr_clear_wakeup_flags(void);
void pwr_clear_rtc_alarm_b_flag(void);
void pwr_enter_standby(void);

#ifdef __cplusplus
}
#endif

#endif /* PWR_STM32_H */
