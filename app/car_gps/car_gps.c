/*
 * car_gps.c - host time sync, RTC power schedule and STANDBY handling.
 * Ported from app_gps.c of the CubeMX firmware. The RTC keeps Beijing
 * wall-clock time (same convention as the original firmware).
 */
#include "car_gps.h"

#include <stdlib.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/rtc.h>
#include <zephyr/drivers/bbram.h>
#include <zephyr/kernel.h>

#include "system_def.h"
#include "modbus_data_model.h"
#include "device_param_server.h"
#include "pwr_stm32.h"
#include "board.h"
#include "osal_zephyr.h"
#include "offline_log_service.h"
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(car_gps, CONFIG_LOG_DEFAULT_LEVEL);


#define CAR_RTC_DEV   DEVICE_DT_GET(DT_NODELABEL(rtc))
#define CAR_BBRAM_DEV DEVICE_DT_GET(DT_NODELABEL(bbram))

/* Alarm B is id 1 in the Zephyr STM32 RTC driver (id 0 = Alarm A). */
#define CAR_RTC_ALARM_B_ID 1U
/* RTC_BKP_DR1 = second 32-bit backup register (offset 4 from BKP base). */
#define CAR_RTC_BKP_DR1_OFFSET 4U

#define RTC_PARAM_POWER_ON_KEY  "rtc.power_on"
#define RTC_PARAM_POWER_OFF_KEY "rtc.power_off"

static uint8_t s_gps_synced;
static bool rtc_params_registered;
static uint16_t rtc_param_cached_off;
static uint16_t rtc_param_cached_on;
static bool rtc_param_cache_valid;

static struct device_param_desc rtc_param_desc[] = {
	{
		.key = RTC_PARAM_POWER_ON_KEY,
		.type = DEVICE_PARAM_TYPE_STRING,
		.default_value = "0700",
		.range = "HHMM 0000..2359",
		.flags = DEVICE_PARAM_F_PERSISTENT,
	},
	{
		.key = RTC_PARAM_POWER_OFF_KEY,
		.type = DEVICE_PARAM_TYPE_STRING,
		.default_value = "1900",
		.range = "HHMM 0000..2359",
		.flags = DEVICE_PARAM_F_PERSISTENT,
	},
};

static bool hhmm_from_str(const char *s, uint16_t *out)
{
	unsigned int h, m;

	if (s == NULL || out == NULL || strlen(s) != 4U ||
	    s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9' ||
	    s[2] < '0' || s[2] > '9' || s[3] < '0' || s[3] > '9') {
		return false;
	}
	h = (unsigned int)((s[0] - '0') * 10U + (s[1] - '0'));
	m = (unsigned int)((s[2] - '0') * 10U + (s[3] - '0'));
	if (h > 23U || m > 59U) {
		return false;
	}
	*out = (uint16_t)((h << 8) | m);
	return true;
}

static void hhmm_to_str(uint16_t hhmm, char *buf, size_t len)
{
	(void)snprintf(buf, len, "%02u%02u",
		       (unsigned int)(hhmm >> 8) & 0xFFU,
		       (unsigned int)hhmm & 0xFFU);
}

static void rtc_schedule_params_register(void)
{
	if (!rtc_params_registered) {
		(void)device_param_server_register_table(rtc_param_desc,
							ARRAY_SIZE(rtc_param_desc));
		rtc_params_registered = true;
	}
}

static int rtc_schedule_param_get(const char *key, uint16_t fallback,
				  uint16_t *out)
{
	char buf[8];

	if (out == NULL) {
		return -EINVAL;
	}
	if (device_param_server_get(key, buf, sizeof(buf)) == 0 &&
	    hhmm_from_str(buf, out)) {
		return 0;
	}
	*out = fallback;
	return -ENOENT;
}

static int rtc_schedule_param_set(const char *key, uint16_t hhmm)
{
	char buf[8];
	int ret;

	hhmm_to_str(hhmm, buf, sizeof(buf));
	ret = device_param_server_set(key, buf);
	if (ret == 0) {
		ret = device_param_server_save();
	}
	return ret;
}

/* Apply persisted schedule at boot, then keep Modbus regs and params in sync. */
static void rtc_schedule_param_sync(void)
{
	uint16_t h_off = 0U;
	uint16_t h_on = 0U;
	uint16_t p_off = 0U;
	uint16_t p_on = 0U;
	bool p_off_ok;
	bool p_on_ok;

	rtc_schedule_params_register();
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_OFF_TIME, &h_off);
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_ON_TIME, &h_on);
	p_off_ok = rtc_schedule_param_get(RTC_PARAM_POWER_OFF_KEY,
					  POWER_OFF_DEFAULT, &p_off) == 0;
	p_on_ok = rtc_schedule_param_get(RTC_PARAM_POWER_ON_KEY,
					 POWER_ON_DEFAULT, &p_on) == 0;

	if (!p_off_ok) {
		(void)rtc_schedule_param_set(RTC_PARAM_POWER_OFF_KEY, h_off);
		p_off = h_off;
	}
	if (!p_on_ok) {
		(void)rtc_schedule_param_set(RTC_PARAM_POWER_ON_KEY, h_on);
		p_on = h_on;
	}

	if (rtc_param_cache_valid &&
	    h_off != rtc_param_cached_off &&
	    p_off == rtc_param_cached_off) {
		/* Modbus holding register changed by the host. */
		(void)rtc_schedule_param_set(RTC_PARAM_POWER_OFF_KEY, h_off);
		p_off = h_off;
	} else if (h_off != p_off) {
		/* Shell param change or first boot: holding follows param. */
		(void)modbus_data_model_write_holding(HOLDING_REG_POWER_OFF_TIME,
						      p_off);
		h_off = p_off;
	}

	if (rtc_param_cache_valid &&
	    h_on != rtc_param_cached_on &&
	    p_on == rtc_param_cached_on) {
		(void)rtc_schedule_param_set(RTC_PARAM_POWER_ON_KEY, h_on);
		p_on = h_on;
	} else if (h_on != p_on) {
		(void)modbus_data_model_write_holding(HOLDING_REG_POWER_ON_TIME,
						      p_on);
		h_on = p_on;
	}

	rtc_param_cached_off = p_off;
	rtc_param_cached_on = p_on;
	rtc_param_cache_valid = true;
}

static uint8_t rtc_bkp_read_magic(void)
{
	uint32_t magic = 0U;

	if (!device_is_ready(CAR_BBRAM_DEV)) {
		return 0U;
	}
	if (bbram_read(CAR_BBRAM_DEV, CAR_RTC_BKP_DR1_OFFSET,
		       sizeof(magic), (uint8_t *)&magic) != 0) {
		return 0U;
	}
	return (magic == RTC_BKP_MAGIC_NUMBER) ? 1U : 0U;
}

static void rtc_bkp_write_magic(void)
{
	uint32_t magic = RTC_BKP_MAGIC_NUMBER;

	if (device_is_ready(CAR_BBRAM_DEV)) {
		(void)bbram_write(CAR_BBRAM_DEV, CAR_RTC_BKP_DR1_OFFSET,
				  sizeof(magic), (uint8_t *)&magic);
	}
}

static void print_internal_rtc_time(void)
{
	struct rtc_time tm = {0};

	if (rtc_get_time(CAR_RTC_DEV, &tm) != 0) {
		LOG_ERR("[RTC] rtc_get_time failed");
		return;
	}
	LOG_INF("[RTC] Internal Beijing Time: %02d:%02d:%02d",
	     tm.tm_hour, tm.tm_min, tm.tm_sec);
}

static void sync_time_from_host(uint16_t host_time_hhmm)
{
	struct rtc_time tm = {0};
	uint8_t target_hour = (uint8_t)((host_time_hhmm >> 8) & 0xFFU);
	uint8_t target_minute = (uint8_t)(host_time_hhmm & 0xFFU);

	(void)rtc_get_time(CAR_RTC_DEV, &tm);
	tm.tm_hour = target_hour;
	tm.tm_min = target_minute;
	tm.tm_sec = 0;

	if (rtc_set_time(CAR_RTC_DEV, &tm) != 0) {
		LOG_ERR("[RTC] rtc_set_time failed");
		return;
	}

	rtc_bkp_write_magic();
	s_gps_synced = 1U;
	LOG_INF("[RTC] Time synced from Host: %02d:%02d",
	     target_hour, target_minute);
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_INF,
				"RTC time synced from host hhmm=%04X",
				host_time_hhmm);
}

static void rtc_power_init(void)
{
	uint16_t current_off_time = 0U;
	struct rtc_time tm = {0};

	LOG_INF("[PWR] System Boot");

	if (pwr_wakeup_from_standby()) {
		LOG_INF("[PWR] from hard standby");
		pwr_clear_standby_flag();
		s_gps_synced = 1U;
		(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
					OFFLINE_LOG_LEVEL_INF,
					"wakeup from STM32 standby "
					"(RTC alarm B triggered)");
	} else {
		LOG_INF("[PWR] cold start");
		if (rtc_bkp_read_magic()) {
			LOG_INF("[PWR] RTC time is valid (Coin Cell active)!");
			s_gps_synced = 1U;
			print_internal_rtc_time();
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_INF,
						"cold start with valid RTC "
						"backup time");
		} else {
			LOG_INF("[PWR] RTC time invalid, waiting for host sync...");
			s_gps_synced = 0U;
			(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
						OFFLINE_LOG_LEVEL_WRN,
						"cold start without valid RTC "
						"time, waiting for host sync");
		}
	}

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

	if (rtc_get_time(CAR_RTC_DEV, &tm) == 0) {
		uint16_t now_hhmm =
			(uint16_t)(((uint8_t)tm.tm_hour << 8) | (uint8_t)tm.tm_min);
		(void)modbus_data_model_write_holding(HOLDING_REG_RTC_TIME, now_hhmm);
		LOG_INF("[PWR] Init RTC to Modbus reg: %02d:%02d",
		     tm.tm_hour, tm.tm_min);
	}

	rtc_schedule_param_sync();
}

static void set_alarm_b(uint8_t local_h, uint8_t local_m)
{
	struct rtc_time alarm = {0};
	uint16_t mask = RTC_ALARM_TIME_MASK_HOUR | RTC_ALARM_TIME_MASK_MINUTE |
			RTC_ALARM_TIME_MASK_SECOND;

	alarm.tm_hour = local_h;
	alarm.tm_min = local_m;
	alarm.tm_sec = 0;

	if (rtc_alarm_set_time(CAR_RTC_DEV, CAR_RTC_ALARM_B_ID, mask,
			       &alarm) != 0) {
		LOG_ERR("[RTC] Alarm B SET FAILED!");
		return;
	}
	LOG_INF("[RTC] Standby Alarm B set: %02d:%02d", local_h, local_m);
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_INF,
				"RTC standby alarm B armed for %02u:%02u",
				local_h, local_m);
}

static void enter_standby(void)
{
	if (!rtc_bkp_read_magic()) {
		LOG_ERR("[PWR-ERR] Backup domain invalid, magic lost");
		return;
	}
	if (!s_gps_synced) {
		LOG_ERR("[PWR-ERR] RTC never synced, abort standby");
		return;
	}

	LOG_INF("[PWR] enter STM32 hard standby mode...");
	(void)offline_log_event(OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_INF,
				"entering STM32 hard standby, RTC alarm "
				"will wake the system");
	(void)offline_log_sync();
	k_msleep(200);
	GPIO_WRITE(gps_en_gpio, 0);
	k_msleep(100);

	pwr_clear_rtc_alarm_b_flag();
	pwr_clear_wakeup_flags();
	pwr_clear_standby_flag();
	pwr_enter_standby();
}

static void rtc_power_schedule_check(void)
{
	struct rtc_time tm = {0};
	uint16_t reg_time = 0U;
	uint16_t off_hhmm = 0U;
	uint16_t on_hhmm = 0U;
	uint16_t now_hhmm;
	int16_t now_minutes;
	int16_t reg_minutes;
	int16_t diff;
	uint8_t beijing_h;
	uint8_t beijing_m;
	bool is_standby_flag = false;
	static uint16_t last_trigger_hhmm = 0xFFFFU;

	if (rtc_get_time(CAR_RTC_DEV, &tm) != 0) {
		return;
	}

	beijing_h = (uint8_t)tm.tm_hour;
	beijing_m = (uint8_t)tm.tm_min;
	now_hhmm = (uint16_t)((beijing_h << 8) | beijing_m);

	/* Host forced time write detection (diff >= 2 minutes). */
	(void)modbus_data_model_read_holding(HOLDING_REG_RTC_TIME, &reg_time);
	now_minutes = (int16_t)(beijing_h * 60 + beijing_m);
	reg_minutes = (int16_t)(((reg_time >> 8) & 0xFFU) * 60 + (reg_time & 0xFFU));
	diff = (int16_t)abs(reg_minutes - now_minutes);
	if (diff > 720) {
		diff = (int16_t)(1440 - diff);
	}
	if (diff >= 2) {
		sync_time_from_host(reg_time);
		now_hhmm = reg_time;
	}

	(void)modbus_data_model_write_holding(HOLDING_REG_RTC_TIME, now_hhmm);

	if (!rtc_bkp_read_magic()) {
		return;
	}

	rtc_schedule_param_sync();

	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_OFF_TIME, &off_hhmm);
	(void)modbus_data_model_read_holding(HOLDING_REG_POWER_ON_TIME, &on_hhmm);

	if (now_hhmm != last_trigger_hhmm) {
		if (now_hhmm == off_hhmm) {
			LOG_INF("[PWR] Auto Trigger: Enter Soft Sleep");
			(void)modbus_data_model_write_coil(COIL_REG_IS_ENTRY_SLEEP_CMD, 1);
			last_trigger_hhmm = now_hhmm;
			(void)offline_log_event(
				OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_INF,
				"RTC schedule: auto power-off at %02u:%02u "
				"(soft sleep)",
				off_hhmm >> 8, off_hhmm & 0xFFU);

			(void)modbus_data_model_read_coil(COIL_REG_CMD_IS_ENTRY_STANDBY,
							 &is_standby_flag);
			if (is_standby_flag == 1U) {
				uint8_t on_h_local = (uint8_t)((on_hhmm >> 8) & 0xFFU);
				set_alarm_b(on_h_local, (uint8_t)(on_hhmm & 0xFFU));
				enter_standby();
			}
		} else if (now_hhmm == on_hhmm) {
			LOG_INF("[PWR] Auto Trigger: Exit Soft Sleep");
			(void)modbus_data_model_write_coil(COIL_REG_IS_ENTRY_SLEEP_CMD, 0);
			last_trigger_hhmm = now_hhmm;
			(void)offline_log_event(
				OFFLINE_LOG_CAT_POWER,
				OFFLINE_LOG_LEVEL_INF,
				"RTC schedule: auto power-on at %02u:%02u "
				"(exit soft sleep)",
				on_hhmm >> 8, on_hhmm & 0xFFU);
		}
	}
}

static void car_gps_thread(void *a, void *b, void *c)
{
	static uint32_t last_5000ms;

	(void)a; (void)b; (void)c;

	/* Physical GPS config/parsing stays disabled (as in the old firmware). */
	rtc_power_init();

	for (;;) {
		if (k_uptime_get_32() - last_5000ms >= 5000U) {
			last_5000ms = k_uptime_get_32();
			rtc_power_schedule_check();
		}
		k_msleep(1000);
	}
}

K_THREAD_STACK_DEFINE(car_gps_stack, 4096);
static struct k_thread car_gps_thread_obj;

void car_gps_start(void)
{
	k_thread_create(&car_gps_thread_obj, car_gps_stack,
			K_THREAD_STACK_SIZEOF(car_gps_stack),
			car_gps_thread, NULL, NULL, NULL,
			OSAL_PRIO_BELOW_NORMAL1, 0, K_NO_WAIT);
	k_thread_name_set(&car_gps_thread_obj, "GPSStandby");
}
