/*
 * pwr_stm32.c - STM32H743 standby control.
 *
 * Zephyr has no direct "enter standby" API, so this small module talks to
 * the PWR/RTC registers through the CMSIS device header (same registers
 * the original HAL code touched).
 */
#include "pwr_stm32.h"
#include <soc.h>

int pwr_wakeup_from_standby(void)
{
	return (PWR->CPUCR & PWR_CPUCR_SBF) ? 1 : 0;
}

void pwr_clear_standby_flag(void)
{
	PWR->CPUCR |= PWR_CPUCR_CSSF;
}

void pwr_clear_wakeup_flags(void)
{
	PWR->WKUPCR |= (PWR_WKUPCR_WKUPC1 | PWR_WKUPCR_WKUPC2 |
			PWR_WKUPCR_WKUPC3 | PWR_WKUPCR_WKUPC4 |
			PWR_WKUPCR_WKUPC5 | PWR_WKUPCR_WKUPC6);
}

void pwr_clear_rtc_alarm_b_flag(void)
{
	RTC->ISR &= ~RTC_ISR_ALRBF;
}

void pwr_enter_standby(void)
{
	/* Enter STANDBY: D1/D2/D3 power down deepsleep + WFI. */
	PWR->CPUCR |= PWR_CPUCR_PDDS_D1 | PWR_CPUCR_PDDS_D2 | PWR_CPUCR_PDDS_D3;
	__DSB();
	__WFI();

	/* In case the wakeup source fires before WFI, clear the deepsleep bit
	 * so the system does not re-enter standby on the next WFI.
	 */
	PWR->CPUCR &= ~(PWR_CPUCR_PDDS_D1 | PWR_CPUCR_PDDS_D2 | PWR_CPUCR_PDDS_D3);
}
