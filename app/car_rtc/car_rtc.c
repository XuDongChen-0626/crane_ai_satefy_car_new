/*
 * car_rtc.c - host time sync, RTC power schedule and STANDBY handling.
 * Historically named car_gps.c (ported from app_gps.c); GPS hardware is no
 * longer used, only the RTC/standby features remain.
 *
 * Time convention: the internal RTC stores UTC, matching time_manager_service
 * (rtc_backend_inside_rtc). Calibration registers H1/H2/H3 and power-on/off
 * schedule registers (H4/H5) use Beijing wall-clock time (UTC+8); the current
 * time is exposed through input registers I7/I8/I9 (year, month<<8|day,
 * hour<<8|minute). The alarm used for hard standby is programmed in UTC.
 */
#include "car_rtc.h"

#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/timeutil.h>

#include "system_def.h"
#include "modbus_data_model.h"
#include "pwr_stm32.h"
#include "board.h"
#include "car_supervisor.h"
#include "offline_log_service.h"
#if defined(CONFIG_TIME_RTC_TRUST_STORE)
#include "rtc_trust_store.h"
#endif
#if defined(CONFIG_TIME_SOURCE_RTC)
#include "time_source_rtc.h"
#endif
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_rtc, CONFIG_LOG_DEFAULT_LEVEL);

#include <time.h>


#define CAR_RTC_DEV   DEVICE_DT_GET(DT_NODELABEL(rtc))

/* Alarm B is id 1 in the Zephyr STM32 RTC driver (id 0 = Alarm A). */
#define CAR_RTC_ALARM_B_ID 1U

#define BEIJING_UTC_OFFSET_HOURS 8
#define BEIJING_UTC_OFFSET_SECONDS (BEIJING_UTC_OFFSET_HOURS * 3600)

#if defined(CONFIG_TIME_RTC_MIN_VALID_UNIX_TIME)
#define CAR_RTC_MIN_VALID_UNIX_S ((int64_t)CONFIG_TIME_RTC_MIN_VALID_UNIX_TIME)
#else
#define CAR_RTC_MIN_VALID_UNIX_S ((int64_t)1704067200) /* 2024-01-01 UTC */
#endif

/* Calibration command registers are "one-shot full calibration" inputs.
 * H1/H2 use 0 as the not-written default (0 is never a valid year/month-day);
 * H3 cannot use 0 because 00:00 is a valid time, so 0xFFFF marks "unset".
 * A partially written command is cleared after RTC_CAL_TIMEOUT_MS. */
#define RTC_CAL_YEAR_DEFAULT      0U
#define RTC_CAL_MONTH_DAY_DEFAULT 0U
#define RTC_CAL_HHMM_DEFAULT      0xFFFFU
#define RTC_CAL_TIMEOUT_MS        (60U * 1000U)
#define RTC_SYNC_OFFLINE_LOG_INTERVAL_MS (60LL * 60LL * 1000LL)

/* The rtc_trust_store record is the single "RTC has been fully calibrated"
 * indicator now; the legacy BBRAM magic is gone. */
static bool rtc_trust_is_valid(void)
{
#if defined(CONFIG_TIME_RTC_TRUST_STORE)
	return rtc_trust_store_is_valid();
#else
	return true;
#endif
}

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
static uint8_t bj_hour_to_utc_hour(uint8_t bj_hour)
{
	return (uint8_t)((bj_hour + 24U - BEIJING_UTC_OFFSET_HOURS) % 24U);
}
#endif

static uint8_t utc_hour_to_bj_hour(uint8_t utc_hour)
{
	return (uint8_t)((utc_hour + BEIJING_UTC_OFFSET_HOURS) % 24U);
}

static int rtc_get_unix_s(int64_t *unix_s)
{
	struct rtc_time rtc_tm;
	struct tm tm_utc;

	if (unix_s == NULL || rtc_get_time(CAR_RTC_DEV, &rtc_tm) != 0) {
		return -EIO;
	}

	tm_utc = (struct tm) {
		.tm_sec = rtc_tm.tm_sec,
		.tm_min = rtc_tm.tm_min,
		.tm_hour = rtc_tm.tm_hour,
		.tm_mday = rtc_tm.tm_mday,
		.tm_mon = rtc_tm.tm_mon,
		.tm_year = rtc_tm.tm_year,
		.tm_isdst = 0,
	};
	*unix_s = timeutil_timegm64(&tm_utc);

	return 0;
}

static int rtc_get_beijing_time(struct tm *bj_out)
{
	int64_t unix_s = 0;
	time_t bj_time;

	if (bj_out == NULL || rtc_get_unix_s(&unix_s) != 0) {
		return -EIO;
	}

	bj_time = (time_t)(unix_s + BEIJING_UTC_OFFSET_SECONDS);
	if (gmtime_r(&bj_time, bj_out) == NULL) {
		return -EINVAL;
	}

	return 0;
}

/* I7 = year, I8 = (month<<8)|day, I9 = (hour<<8)|minute (Beijing). */
static void rtc_update_display_regs(void)
{
	struct tm bj;

	if (rtc_get_beijing_time(&bj) != 0) {
		return;
	}

	(void)modbus_data_model_write_input(
		INPUT_REG_RTC_YEAR, (uint16_t)(bj.tm_year + 1900));
	(void)modbus_data_model_write_input(
		INPUT_REG_RTC_MONTH_DAY,
		(uint16_t)(((bj.tm_mon + 1) << 8) | bj.tm_mday));
	(void)modbus_data_model_write_input(
		INPUT_REG_RTC_TIME_HHMM,
		(uint16_t)((bj.tm_hour << 8) | bj.tm_min));
}

static int rtc_set_from_unix_s(int64_t unix_s)
{
	time_t time_s = (time_t)unix_s;
	struct tm tm_utc;
	struct rtc_time rtc_tm;

	if (unix_s < CAR_RTC_MIN_VALID_UNIX_S ||
	    gmtime_r(&time_s, &tm_utc) == NULL) {
		return -EINVAL;
	}

	rtc_tm = (struct rtc_time) {
		.tm_sec = tm_utc.tm_sec,
		.tm_min = tm_utc.tm_min,
		.tm_hour = tm_utc.tm_hour,
		.tm_mday = tm_utc.tm_mday,
		.tm_mon = tm_utc.tm_mon,
		.tm_year = tm_utc.tm_year,
		.tm_wday = tm_utc.tm_wday,
		.tm_yday = tm_utc.tm_yday,
		.tm_isdst = 0,
		.tm_nsec = 0,
	};

	return rtc_set_time(CAR_RTC_DEV, &rtc_tm);
}

/* Refresh time_manager with the RTC value just written and (re)create the
 * trust record. Only meaningful once the RTC date is valid. */
static void rtc_refresh_time_manager_trust(int64_t unix_s)
{
#if defined(CONFIG_TIME_RTC_TRUST_STORE) && defined(CONFIG_TIME_SOURCE_RTC)
	if (unix_s < CAR_RTC_MIN_VALID_UNIX_S) {
		return;
	}

	if (rtc_trust_store_mark_valid(RTC_TRUST_SOURCE_MANUAL, unix_s) == 0) {
		(void)time_source_rtc_refresh();
	}
#else
	(void)unix_s;
#endif
}

static void print_internal_rtc_time(void)
{
	struct rtc_time tm = {0};

	if (rtc_get_time(CAR_RTC_DEV, &tm) != 0) {
		LOG_ERR("[RTC] rtc_get_time failed");
		return;
	}
	LOG_INF("[RTC] Internal UTC Time: %02d:%02d:%02d, "
		"Beijing Time: %02d:%02d:%02d",
		tm.tm_hour, tm.tm_min, tm.tm_sec,
		utc_hour_to_bj_hour((uint8_t)tm.tm_hour),
		tm.tm_min, tm.tm_sec);
}

static bool host_calendar_date_valid(uint16_t year, uint16_t month_day)
{
	static const uint8_t days_in_month[] = {
		31U, 28U, 31U, 30U, 31U, 30U,
		31U, 31U, 30U, 31U, 30U, 31U,
	};
	uint8_t month = (uint8_t)(month_day >> 8);
	uint8_t day = (uint8_t)(month_day & 0xFFU);
	bool leap;
	uint8_t max_day;

	if (year < 2000U || year > 2099U || month < 1U || month > 12U) {
		return false;
	}

	leap = (year % 4U == 0U) &&
	       (year % 100U != 0U || year % 400U == 0U);
	max_day = days_in_month[month - 1U];
	if (month == 2U && leap) {
		max_day++;
	}

	return day >= 1U && day <= max_day;
}

static bool host_hhmm_valid(uint16_t hhmm)
{
	return ((hhmm >> 8) & 0xFFU) <= 23U && (hhmm & 0xFFU) <= 59U;
}

/* Convert host Beijing wall-clock fields (seconds forced to 0) to UTC unix. */
static bool host_cal_fields_to_unix(uint16_t year, uint16_t month_day,
				    uint16_t hhmm, int64_t *unix_s)
{
	struct tm bj_tm;
	int64_t bj_as_utc;

	if (unix_s == NULL || !host_calendar_date_valid(year, month_day) ||
	    !host_hhmm_valid(hhmm)) {
		return false;
	}

	bj_tm = (struct tm) {
		.tm_year = (int)year - 1900,
		.tm_mon = (int)((month_day >> 8) & 0xFFU) - 1,
		.tm_mday = (int)(month_day & 0xFFU),
		.tm_hour = (int)((hhmm >> 8) & 0xFFU),
		.tm_min = (int)(hhmm & 0xFFU),
		.tm_sec = 0,
		.tm_isdst = 0,
	};

	/* timeutil_timegm64() interprets the fields as UTC; Beijing is UTC+8,
	 * so the real UTC instant is eight hours earlier.
	 */
	bj_as_utc = timeutil_timegm64(&bj_tm);
	*unix_s = bj_as_utc - BEIJING_UTC_OFFSET_SECONDS;

	return *unix_s >= CAR_RTC_MIN_VALID_UNIX_S;
}

/* Full calibration over H1 (year), H2 (month<<8|day), H3 (hour<<8|minute),
 * all in Beijing time. Seconds are always set to 0.
 * Returns 0 on success so the caller can consume the calibration command. */
static int sync_date_time_from_host(uint16_t cal_year, uint16_t cal_month_day,
				    uint16_t cal_hhmm)
{
	int64_t unix_s = 0;
	static int64_t last_offline_log_ms;
	static bool offline_log_recorded;
	const int64_t now_ms = k_uptime_get();

	if (!host_cal_fields_to_unix(cal_year, cal_month_day, cal_hhmm,
				     &unix_s)) {
		LOG_WRN("[RTC] Invalid host calibration: year=%u md=%04X "
			"hhmm=%04X", cal_year, cal_month_day, cal_hhmm);
		return -EINVAL;
	}

	if (rtc_set_from_unix_s(unix_s) != 0) {
		LOG_ERR("[RTC] rtc date/time set failed");
		return -EIO;
	}

	LOG_INF("[RTC] Date/Time synced from Host (Beijing): "
		"%04u-%02u-%02u %02u:%02u:00",
		cal_year, (cal_month_day >> 8) & 0xFFU,
		cal_month_day & 0xFFU,
		(cal_hhmm >> 8) & 0xFFU, cal_hhmm & 0xFFU);
	if (!offline_log_recorded ||
	    now_ms - last_offline_log_ms >=
		    RTC_SYNC_OFFLINE_LOG_INTERVAL_MS) {
		int log_ret = offline_log_event(
			OFFLINE_LOG_CAT_POWER, OFFLINE_LOG_LEVEL_INF,
			"RTC date/time synced from host "
			"%04u-%02u-%02u %02u:%02u:00 (Beijing)",
			cal_year, (cal_month_day >> 8) & 0xFFU,
			cal_month_day & 0xFFU,
			(cal_hhmm >> 8) & 0xFFU, cal_hhmm & 0xFFU);

		if (log_ret == 0) {
			last_offline_log_ms = now_ms;
			offline_log_recorded = true;
		}
	}

	rtc_refresh_time_manager_trust(unix_s);
	return 0;
}

/*
 * The schedule test is "now == off -> sleep" / "now == on -> wake up", and the
 * sleep branch wins when both times are equal (the wake-up test is an else-if),
 * so an identical pair would put the car to sleep with no automatic wake-up.
 * Keep the stored pair distinct: when the host writes the same time into both
 * registers, move the wake-up time one minute later (23:59 wraps to 00:00) and
 * store it in H4.
 *
 * H5 == 0 is the "not configured" default (rtc_power_init() replaces it with
 * 19:00/07:00), so that state is left alone.
 */
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
static void rtc_normalize_schedule(uint16_t off_hhmm, uint16_t *on_hhmm)
{
	uint8_t hour;
	uint8_t minute;

	if (on_hhmm == NULL || off_hhmm == 0U ||
	    *on_hhmm != off_hhmm || !host_hhmm_valid(off_hhmm)) {
		return;
	}

	hour = (uint8_t)((off_hhmm >> 8) & 0xFFU);
	minute = (uint8_t)(off_hhmm & 0xFFU);
	if (++minute >= 60U) {
		minute = 0U;
		hour = (uint8_t)((hour + 1U) % 24U);
	}

	*on_hhmm = (uint16_t)(((uint16_t)hour << 8) | minute);
	(void)modbus_data_model_write_holding(HOLDING_REG_POWER_ON_TIME,
					      *on_hhmm);
	LOG_WRN("[PWR] power-on time equals power-off time, wake-up moved to "
		"%02u:%02u", hour, minute);
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER, OFFLINE_LOG_LEVEL_WRN,
				"RTC schedule: on-time was equal to off-time "
				"(%02u:%02u), moved one minute later",
				hour, minute);
}
#endif

static void rtc_power_init(void)
{
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	uint16_t current_off_time = 0U;
	uint16_t current_on_time = 0U;
#endif

	LOG_INF("[PWR] System Boot");

	if (pwr_wakeup_from_standby()) {
		LOG_INF("[PWR] from hard standby");
		pwr_clear_standby_flag();
		(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"wakeup from STM32 standby "
					"(RTC alarm B triggered)");
	} else {
		LOG_INF("[PWR] cold start");
		if (rtc_trust_is_valid()) {
			LOG_INF("[PWR] RTC time trusted (trust record valid)");
			print_internal_rtc_time();
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_INF,
						"cold start with valid RTC "
						"trust record");
		} else {
			LOG_WRN("[PWR] No trusted RTC time, waiting for host "
				"full calibration...");
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_WRN,
						"cold start without valid RTC "
						"time, waiting for host "
						"full calibration");
		}
	}

#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_OFF_TIME,
					    &current_off_time);
	if (current_off_time == 0U) {
		(void)modbus_data_model_write_holding(HOLDING_REG_POWER_OFF_TIME,
						    POWER_OFF_DEFAULT);
		(void)modbus_data_model_write_holding(HOLDING_REG_POWER_ON_TIME,
						    POWER_ON_DEFAULT);
		LOG_INF("[PWR] Init default schedule: OFF=%02d:%02d, ON=%02d:%02d",
		     POWER_OFF_DEFAULT >> 8, POWER_OFF_DEFAULT & 0xFFU,
		     POWER_ON_DEFAULT >> 8, POWER_ON_DEFAULT & 0xFFU);
		(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"RTC schedule defaults initialized "
					"off=%02u:%02u on=%02u:%02u",
					POWER_OFF_DEFAULT >> 8,
					POWER_OFF_DEFAULT & 0xFFU,
					POWER_ON_DEFAULT >> 8,
					POWER_ON_DEFAULT & 0xFFU);
	}

	/* Never leave an ambiguous on/off pair behind (see the helper). */
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_OFF_TIME,
					    &current_off_time);
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_ON_TIME,
					     &current_on_time);
	rtc_normalize_schedule(current_off_time, &current_on_time);
#endif

	/* Publish current Beijing date/time on the input registers. */
	rtc_update_display_regs();
}

/* local_h/local_m are Beijing time; the RTC/alarm counters are UTC. */
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
static void set_alarm_b(uint8_t beijing_h, uint8_t beijing_m)
{
	struct rtc_time alarm = {0};
	uint16_t mask = RTC_ALARM_TIME_MASK_HOUR | RTC_ALARM_TIME_MASK_MINUTE |
			RTC_ALARM_TIME_MASK_SECOND;

	alarm.tm_hour = bj_hour_to_utc_hour(beijing_h);
	alarm.tm_min = beijing_m;
	alarm.tm_sec = 0;

	if (rtc_alarm_set_time(CAR_RTC_DEV, CAR_RTC_ALARM_B_ID, mask,
			       &alarm) != 0) {
		LOG_ERR("[RTC] Alarm B SET FAILED!");
		return;
	}
	LOG_INF("[RTC] Standby Alarm B set (Beijing): %02d:%02d",
		beijing_h, beijing_m);
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_INF,
				"RTC standby alarm B armed for %02u:%02u",
				beijing_h, beijing_m);
}

static void enter_standby(void)
{
	if (!rtc_trust_is_valid()) {
		LOG_ERR("[PWR-ERR] RTC not trusted, abort standby");
		return;
	}

	LOG_INF("[PWR] enter STM32 hard standby mode...");
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_INF,
				"entering STM32 hard standby, RTC alarm "
				"will wake the system");
	(void)offline_log_sync();

	/* Cut the rails the car controls before the MCU powers down; the pins
	 * float during standby (hardware has no pull-downs, which is accepted). */
	car_supervisor_standby_prepare();
	(void)offline_log_sync();
	k_msleep(200);

	pwr_clear_rtc_alarm_b_flag();
	pwr_clear_wakeup_flags();
	pwr_clear_standby_flag();
	pwr_enter_standby();

	/* Only reached when STANDBY was not entered (see pwr_enter_standby());
	 * put the rails back so the car keeps working instead of staying
	 * powered down half-way until the next reboot. */
	car_supervisor_standby_restore();
}
#endif

/*
 * Host calibration command: H1 = year, H2 = month<<8|day, H3 = hour<<8|minute
 * (Beijing wall clock, seconds forced to 0). The host may write the three
 * registers one by one; the calibration runs only when all of them left their
 * "not written" default and the resulting date/time is valid, and it consumes
 * them afterwards (H1 = 0, H2 = 0, H3 = 0xFFFF). H3 cannot use 0 as default
 * because 00:00 is valid, so 0xFFFF means "unset". A partial command is
 * abandoned after RTC_CAL_TIMEOUT_MS so a stale half-command cannot be
 * completed much later.
 *
 * This deliberately runs before (and independently of) the RTC time read: an
 * unreadable RTC must not leave a written command register unconsumed without
 * any trace.
 */
static const char *cal_pending_reason(uint16_t year, uint16_t month_day,
				      uint16_t hhmm)
{
	if (year == RTC_CAL_YEAR_DEFAULT ||
	    month_day == RTC_CAL_MONTH_DAY_DEFAULT ||
	    hhmm == RTC_CAL_HHMM_DEFAULT) {
		return "H1/H2/H3 not all written";
	}
	if (!host_calendar_date_valid(year, month_day)) {
		return "invalid H1/H2 (year 2000..2099, H2 = month<<8|day)";
	}
	if (!host_hhmm_valid(hhmm)) {
		return "invalid H3 (H3 = hour<<8|minute)";
	}

	return "fields valid but the RTC write was rejected";
}

static void rtc_host_calibration_check(void)
{
	uint16_t reg_time = RTC_CAL_HHMM_DEFAULT;
	uint16_t cal_year = RTC_CAL_YEAR_DEFAULT;
	uint16_t cal_month_day = RTC_CAL_MONTH_DAY_DEFAULT;
	bool cal_complete;
	bool cal_pending = false;
	bool cal_changed;
	bool cal_applied = false;
	static uint16_t prev_cal_year = RTC_CAL_YEAR_DEFAULT;
	static uint16_t prev_cal_month_day = RTC_CAL_MONTH_DAY_DEFAULT;
	static uint16_t prev_cal_hhmm = RTC_CAL_HHMM_DEFAULT;
	static uint32_t cal_pending_since_ms;

	(void)modbus_data_model_read_holding(HOLDING_REG_RTC_YEAR,
					    &cal_year);
	(void)modbus_data_model_read_holding(HOLDING_REG_RTC_MONTH_DAY,
					    &cal_month_day);
	(void)modbus_data_model_read_holding(HOLDING_REG_RTC_TIME, &reg_time);

	cal_complete =
		cal_year != RTC_CAL_YEAR_DEFAULT &&
		cal_month_day != RTC_CAL_MONTH_DAY_DEFAULT &&
		reg_time != RTC_CAL_HHMM_DEFAULT &&
		host_calendar_date_valid(cal_year, cal_month_day) &&
		host_hhmm_valid(reg_time);

	cal_changed = cal_year != prev_cal_year ||
		      cal_month_day != prev_cal_month_day ||
		      reg_time != prev_cal_hhmm;

	if (cal_complete) {
		if (sync_date_time_from_host(cal_year, cal_month_day,
					     reg_time) == 0) {
			cal_applied = true;
			/* Consume the one-shot command registers. */
			(void)modbus_data_model_write_holding(
				HOLDING_REG_RTC_YEAR,
				RTC_CAL_YEAR_DEFAULT);
			(void)modbus_data_model_write_holding(
				HOLDING_REG_RTC_MONTH_DAY,
				RTC_CAL_MONTH_DAY_DEFAULT);
			(void)modbus_data_model_write_holding(
				HOLDING_REG_RTC_TIME,
				RTC_CAL_HHMM_DEFAULT);
			prev_cal_year = RTC_CAL_YEAR_DEFAULT;
			prev_cal_month_day = RTC_CAL_MONTH_DAY_DEFAULT;
			prev_cal_hhmm = RTC_CAL_HHMM_DEFAULT;
			cal_pending_since_ms = 0U;
			LOG_INF("[RTC] Host calibration applied, "
				"H1..H3 consumed");
		} else {
			/* All fields set but rejected (e.g. before 2024):
			 * keep pending so the host can correct them. */
			cal_pending = true;
		}
	} else {
		cal_pending =
			cal_year != RTC_CAL_YEAR_DEFAULT ||
			cal_month_day != RTC_CAL_MONTH_DAY_DEFAULT ||
			reg_time != RTC_CAL_HHMM_DEFAULT;
	}

	if (!cal_applied && cal_pending) {
		if (cal_changed || cal_pending_since_ms == 0U) {
			cal_pending_since_ms = k_uptime_get_32();
		}
		prev_cal_year = cal_year;
		prev_cal_month_day = cal_month_day;
		prev_cal_hhmm = reg_time;

		if (cal_changed) {
			/* Say which field is wrong, once per write. */
			LOG_WRN("[RTC] Host calibration pending: H1=%u "
				"H2=0x%04X H3=0x%04X - %s; cleared if not "
				"completed within %u s",
				cal_year, cal_month_day, reg_time,
				cal_pending_reason(cal_year, cal_month_day,
						   reg_time),
				RTC_CAL_TIMEOUT_MS / 1000U);
		}

		if (k_uptime_get_32() - cal_pending_since_ms >=
		    RTC_CAL_TIMEOUT_MS) {
			LOG_WRN("[RTC] Host calibration abandoned after %u s, "
				"H1..H3 cleared (H1=%u H2=0x%04X H3=0x%04X - %s)",
				RTC_CAL_TIMEOUT_MS / 1000U, cal_year,
				cal_month_day, reg_time,
				cal_pending_reason(cal_year, cal_month_day,
						   reg_time));
			(void)offline_log_event(
				OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_WRN,
				"RTC calibration abandoned: H1=%u H2=0x%04X "
				"H3=0x%04X (%s), registers cleared",
				cal_year, cal_month_day, reg_time,
				cal_pending_reason(cal_year, cal_month_day,
						   reg_time));
			(void)modbus_data_model_write_holding(
				HOLDING_REG_RTC_YEAR,
				RTC_CAL_YEAR_DEFAULT);
			(void)modbus_data_model_write_holding(
				HOLDING_REG_RTC_MONTH_DAY,
				RTC_CAL_MONTH_DAY_DEFAULT);
			(void)modbus_data_model_write_holding(
				HOLDING_REG_RTC_TIME,
				RTC_CAL_HHMM_DEFAULT);
			cal_pending_since_ms = 0U;
			prev_cal_year = RTC_CAL_YEAR_DEFAULT;
			prev_cal_month_day = RTC_CAL_MONTH_DAY_DEFAULT;
			prev_cal_hhmm = RTC_CAL_HHMM_DEFAULT;
		}
	} else if (!cal_applied) {
		cal_pending_since_ms = 0U;
		prev_cal_year = RTC_CAL_YEAR_DEFAULT;
		prev_cal_month_day = RTC_CAL_MONTH_DAY_DEFAULT;
		prev_cal_hhmm = RTC_CAL_HHMM_DEFAULT;
	}
}

static void rtc_power_schedule_check(void)
{
	struct rtc_time tm = {0};
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	uint16_t off_hhmm = 0U;
	uint16_t on_hhmm = 0U;
#endif
	uint16_t now_hhmm;
	uint8_t beijing_h;
	uint8_t beijing_m;
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	bool is_standby_flag = false;
#endif
	int ret;
#if defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	static uint16_t last_trigger_hhmm = 0xFFFFU;
#endif

	/* Host calibration command (H1..H3); consumed when it applies. */
	rtc_host_calibration_check();

	ret = rtc_get_time(CAR_RTC_DEV, &tm);
	if (ret != 0) {
		/* Logged once per boot: without a readable RTC the schedule cannot
		 * be evaluated and the date/time input registers stay empty (the
		 * offline log then shows [uptime ...] timestamps).
		 *
		 * -ENODATA means the calendar has never been initialised - a fresh
		 * board or one without a charged backup battery - which the host
		 * calibration below fixes. Any other code points at a driver or
		 * hardware problem (e.g. the LSE not starting).
		 */
		LOG_WRN_ONCE("[RTC] rtc_get_time failed (%d): schedule check and "
			     "time registers disabled until the RTC is "
			     "readable again", ret);
		return;
	}

	beijing_h = utc_hour_to_bj_hour((uint8_t)tm.tm_hour);
	beijing_m = (uint8_t)tm.tm_min;
	now_hhmm = (uint16_t)((beijing_h << 8) | beijing_m);

	/* Publish current Beijing date/time on the input registers. */
	rtc_update_display_regs();

	if (!rtc_trust_is_valid()) {
		return;
	}

	/* Do not enter soft sleep or STM32 standby while HTTP OTA is writing
	 * slot1. Time display and host calibration above still run normally. */
	if (is_ota_updating != 0U) {
		return;
	}

#if !defined(CONFIG_CAR_CRANE_TYPE_FLAT_TOP)
	/* Luffing-jib keeps RTC time sync but has no sleep/standby schedule. */
	return;
#else
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_OFF_TIME, &off_hhmm);
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_ON_TIME, &on_hhmm);

	/* The host may have stored the same time in both registers. */
	rtc_normalize_schedule(off_hhmm, &on_hhmm);

	if (now_hhmm != last_trigger_hhmm) {
		if (now_hhmm == off_hhmm) {
			last_trigger_hhmm = now_hhmm;

			(void)modbus_data_model_read_coil(COIL_REG_CMD_IS_ENTRY_STANDBY,
							 &is_standby_flag);
			if (is_standby_flag == 1U) {
				/* Hard standby is not "soft sleep + power down":
				 * car_supervisor_standby_prepare() cuts every
				 * rail itself, and C8/C28 are deliberately left
				 * clear so the car comes back running (not in
				 * soft sleep) when the RTC alarm wakes it. */
				uint8_t on_h_local = (uint8_t)((on_hhmm >> 8) & 0xFFU);
				set_alarm_b(on_h_local, (uint8_t)(on_hhmm & 0xFFU));
				(void)offline_log_event(
					OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"RTC schedule: auto power-off at "
					"%02u:%02u (hard standby)",
					off_hhmm >> 8, off_hhmm & 0xFFU);
				enter_standby();
			} else {
				LOG_INF("[PWR] Auto Trigger: Enter Soft Sleep");
				(void)modbus_data_model_write_coil(
					COIL_REG_IS_ENTRY_SLEEP_CMD, 1);
				(void)offline_log_event(
					OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"RTC schedule: auto power-off at "
					"%02u:%02u (soft sleep)",
					off_hhmm >> 8, off_hhmm & 0xFFU);
			}
		} else if (now_hhmm == on_hhmm) {
			bool sleep_cmd = false;
			bool sleep_status = false;

			last_trigger_hhmm = now_hhmm;

			(void)modbus_data_model_read_coil(
				COIL_REG_IS_ENTRY_SLEEP_CMD, &sleep_cmd);
			(void)modbus_data_model_read_coil(
				COIL_REG_IS_IN_SLEEP_STATUS, &sleep_status);

			/*
			 * C8 is the request and C28 is the actual state. A reset
			 * from STANDBY, or a boot that starts between the off and
			 * on times, has neither set and is already running.
			 */
			if (sleep_cmd || sleep_status) {
				int sync_ret;

				/*
				 * Scheduled wake-up is a controlled reboot. Leave
				 * C8/C28 set so the supervisor cannot race us and
				 * restore the rails before the reset; both coils
				 * return to their non-persistent zero defaults.
				 */
				LOG_INF("[PWR] Auto Trigger: Planned reboot from "
					"soft sleep");
				(void)offline_log_event(
					OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"soft sleep wake: planned reboot "
					"(scheduled power-on %02u:%02u)",
					on_hhmm >> 8, on_hhmm & 0xFFU);
				sync_ret = offline_log_sync();
				if (sync_ret < 0) {
					LOG_WRN("[PWR] Offline log sync before "
						"planned reboot failed: %d",
						sync_ret);
				}
				sys_reboot(SYS_REBOOT_COLD);
			}
		}
	}
#endif
}

static void car_rtc_thread(void *a, void *b, void *c)
{
	static uint32_t last_5000ms;

	(void)a; (void)b; (void)c;

	/* GPS is not present; keep RTC time sync and the flat-top schedule. */
	rtc_power_init();

	for (;;) {
		if (k_uptime_get_32() - last_5000ms >= 5000U) {
			last_5000ms = k_uptime_get_32();
			rtc_power_schedule_check();
		}
		k_msleep(1000);
	}
}

K_THREAD_STACK_DEFINE(car_rtc_stack, 4096);
static struct k_thread car_rtc_thread_obj;

void car_rtc_start(void)
{
	k_thread_create(&car_rtc_thread_obj, car_rtc_stack,
			K_THREAD_STACK_SIZEOF(car_rtc_stack),
			car_rtc_thread, NULL, NULL, NULL,
			K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	k_thread_name_set(&car_rtc_thread_obj, "RtcPwrSched");
}
