#ifndef CAR_SUPERVISOR_H
#define CAR_SUPERVISOR_H

#ifdef __cplusplus
extern "C" {
#endif

void car_supervisor_start(void);

/*
 * Turn off every rail the car controls (laser/bridge/CCTV/485/Ethernet) just
 * before the MCU enters STM32 standby. Called from the RTC power schedule.
 */
void car_supervisor_standby_prepare(void);

/*
 * Undo the prepare step when the MCU failed to enter standby (the WFI returned
 * because a wake-up source was already pending): switch the supplies that the
 * supervisor does not drive from host commands back on.
 */
void car_supervisor_standby_restore(void);

#ifdef __cplusplus
}
#endif

#endif /* CAR_SUPERVISOR_H */
