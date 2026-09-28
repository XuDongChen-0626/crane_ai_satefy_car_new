/*
 * car_modbus_app.c - project Modbus register map.
 *
 * The table is dense (all addresses 0..size-1) so that every register in the
 * old 50/50/40 arrays remains readable and writable, keeping host software
 * compatible.
 */
#include <zephyr/app_version.h>
#include <zephyr/init.h>
#include <zephyr/linker/section_tags.h>
#include <zephyr/logging/log.h>
#include <zephyr/devicetree/partitions.h>
#include <zephyr/sys/util.h>

#include <string.h>

#include "modbus_data_model.h"
#include "modbus_tcp_server.h"
#if defined(CONFIG_MODBUS_DATA_MODEL_STORE_FLASH)
#include "modbus_data_model_store.h"
#include "modbus_data_model_store_flash.h"
#endif

#include "system_def.h"

LOG_MODULE_REGISTER(car_modbus_app, CONFIG_LOG_DEFAULT_LEVEL);

#if defined(CONFIG_MODBUS_DATA_MODEL_STORE_FLASH)
static struct modbus_data_model_store_backend car_store_backend;

static int car_modbus_store_init(void)
{
	static const struct modbus_data_model_flash_store_config flash_cfg = {
		.flash_area_id =
			DT_FIXED_PARTITION_ID(DT_NODELABEL(modbus_store_partition)),
	};
	static const struct modbus_data_model_store_config store_cfg = {
		.backend = &car_store_backend,
		.save_delay_ms = 3000,
	};
	int err;

	err = modbus_data_model_flash_store_backend_init(&flash_cfg,
							 &car_store_backend);
	if (err != 0) {
		LOG_ERR("modbus flash store backend init failed: %d", err);
		return err;
	}

	err = modbus_data_model_store_init(&store_cfg);
	if (err != 0) {
		LOG_ERR("modbus data model store init failed: %d", err);
		return err;
	}

	LOG_INF("Car Modbus persistent store ready");
	return 0;
}
#endif

#define CAR_MODBUS_COIL_ADDRESS_SIZE    APP_COIL_SIZE
#define CAR_MODBUS_INPUT_ADDRESS_SIZE   APP_INPUT_SIZE
#define CAR_MODBUS_HOLDING_ADDRESS_SIZE APP_HOLDING_SIZE

#define CAR_CRANE_TYPE_DEFAULT \
	(IS_ENABLED(CONFIG_CAR_CRANE_TYPE_LUFFING_JIB) ? \
	 CRANE_TYPE_LUFFING : CRANE_TYPE_FLAT_TOP)

/* ------------------------------------------------------------------ */
/* Coil table (dense 0..39)                                            */
/* ------------------------------------------------------------------ */
#define COIL_ROW(_addr, _default_on) \
	{ .name = "C" #_addr, .addr = (_addr), \
	  .default_value = (_default_on), .flags = MODBUS_REG_ACCESS_RW }

static struct modbus_data_model_coil coil_table[] __dtcm_data_section = {
	COIL_ROW(0U, false),  /* reboot command */
	COIL_ROW(1U, false),  /* 3V3 power command (0 = on) */
	COIL_ROW(2U, false),  /* 5V power command */
	COIL_ROW(3U, false),  /* laser power command */
	COIL_ROW(4U, false),  /* 4G power command */
	COIL_ROW(5U, false),  /* bridge power command (reserved) */
	COIL_ROW(6U, false),  /* allow hardware standby */
	COIL_ROW(7U, false),  /* power save command (reserved) */
	COIL_ROW(8U, false),  /* sleep mode command */
	COIL_ROW(9U, false),
	COIL_ROW(10U, false),
	COIL_ROW(11U, false),
	COIL_ROW(12U, false),
	COIL_ROW(13U, false),
	COIL_ROW(14U, false),
	COIL_ROW(15U, false),
	COIL_ROW(16U, false),  /* 3V3 status (0 = on) */
	COIL_ROW(17U, false),  /* 5V status */
	COIL_ROW(18U, false),  /* laser status */
	COIL_ROW(19U, false),  /* 4G status */
	COIL_ROW(20U, false),  /* power save status */
	COIL_ROW(21U, false),  /* BMS charging */
	COIL_ROW(22U, false),  /* bridge offline */
	COIL_ROW(23U, false),  /* BMS readable */
	COIL_ROW(24U, false),  /* MPPT readable */
	COIL_ROW(25U, false),  /* laser1 readable */
	COIL_ROW(26U, false),  /* laser2 readable */
	COIL_ROW(27U, false),  /* CCTV offline */
	COIL_ROW(28U, false),  /* sleep status */
	COIL_ROW(29U, false),  /* bridge power status */
	COIL_ROW(30U, false),  /* IMU not readable (luffing-jib only) */
	COIL_ROW(31U, false),
	COIL_ROW(32U, false),
	COIL_ROW(33U, false),
	COIL_ROW(34U, false),
	COIL_ROW(35U, false),
	COIL_ROW(36U, false),
	COIL_ROW(37U, false),
	COIL_ROW(38U, false),
	COIL_ROW(39U, false),
};

/* ------------------------------------------------------------------ */
/* Input register table (dense 0..49)                                  */
/* ------------------------------------------------------------------ */
#define INPUT_ROW(_addr, _default_val) \
	{ .name = "I" #_addr, .addr = (_addr), \
	  .default_value = (_default_val), .flags = MODBUS_REG_ACCESS_RW }

static struct modbus_data_model_input input_register_table[] __dtcm_data_section = {
	INPUT_ROW(0U, 0U),   /* hardware version high */
	INPUT_ROW(1U, 0U),   /* hardware version low */
	INPUT_ROW(2U, 0U),   /* software version high */
	INPUT_ROW(3U, 0U),   /* software version low */
	INPUT_ROW(4U, 0U),   /* compile MMDD */
	INPUT_ROW(5U, 0U),   /* compile HHMM */
	INPUT_ROW(6U, CAR_CRANE_TYPE_DEFAULT), /* crane type */
	INPUT_ROW(7U, 0U),        /* current year (Beijing) */
	INPUT_ROW(8U, 0U),        /* current month<<8|day */
	INPUT_ROW(9U, 0U),        /* current hour<<8|minute */
	INPUT_ROW(10U, 0U),
	INPUT_ROW(11U, 0U),
	INPUT_ROW(12U, 0U),
	INPUT_ROW(13U, 0U),
	INPUT_ROW(14U, 0U),
	INPUT_ROW(15U, 0U),
	INPUT_ROW(16U, 0U),
	INPUT_ROW(17U, 0U),  /* BMS battery level */
	INPUT_ROW(18U, 0U),  /* BMS remain discharge time */
	INPUT_ROW(19U, 0U),  /* BMS remain charge time */
	INPUT_ROW(20U, 0U),  /* BMS total voltage */
	INPUT_ROW(21U, 0U),  /* BMS total current */
	INPUT_ROW(22U, 0U),  /* MPPT array voltage (not polled) */
	INPUT_ROW(23U, 0U),  /* MPPT array current (not polled) */
	INPUT_ROW(24U, 0U),  /* MPPT load voltage (not polled) */
	INPUT_ROW(25U, 0U),  /* MPPT charge status */
	INPUT_ROW(26U, 0U),
	INPUT_ROW(27U, 0U),
	INPUT_ROW(28U, 0U),
	INPUT_ROW(29U, 0U),
	INPUT_ROW(30U, 0U),
	INPUT_ROW(31U, 0U),
	INPUT_ROW(32U, 0U),  /* laser1 distance */
	INPUT_ROW(33U, 0U),  /* laser2 distance */
	/* IMU roll/pitch (int32 millidegree): start at the out-of-range
	 * sentinel (INT32_MIN) so the host sees "no valid attitude yet" until
	 * the first successful sample, and again after the health service
	 * detects the IMU offline. */
	INPUT_ROW(INPUT_REG_IMU_ROLL_HIGH, IMU_OFFLINE_SENTINEL_HIGH),
	INPUT_ROW(INPUT_REG_IMU_ROLL_LOW, IMU_OFFLINE_SENTINEL_LOW),
	INPUT_ROW(INPUT_REG_IMU_PITCH_HIGH, IMU_OFFLINE_SENTINEL_HIGH),
	INPUT_ROW(INPUT_REG_IMU_PITCH_LOW, IMU_OFFLINE_SENTINEL_LOW),
	INPUT_ROW(38U, 0U),
	INPUT_ROW(39U, 0U),
	INPUT_ROW(40U, 0U),
	INPUT_ROW(41U, 0U),
	INPUT_ROW(42U, 0U),
	INPUT_ROW(43U, 0U),
	INPUT_ROW(44U, 0U),
	INPUT_ROW(45U, 0U),
	INPUT_ROW(46U, 0U),
	INPUT_ROW(47U, 0U),
	INPUT_ROW(48U, 0U),
	INPUT_ROW(49U, 0U),
};

/* ------------------------------------------------------------------ */
/* Holding register table (dense 0..49)                                */
/* ------------------------------------------------------------------ */
#define HOLDING_ROW(_addr, _default_val) \
	{ .name = "H" #_addr, .addr = (_addr), \
	  .default_value = (_default_val), .flags = MODBUS_REG_ACCESS_RW }

static struct modbus_data_model_holding holding_register_table[] __dtcm_data_section = {
	HOLDING_ROW(0U, 0U),
	{ .name = "H1", .addr = HOLDING_REG_RTC_YEAR, .default_value = 0U,
	  .flags = MODBUS_REG_ACCESS_RW },  /* RTC cal year (e.g. 2026) */
	{ .name = "H2", .addr = HOLDING_REG_RTC_MONTH_DAY, .default_value = 0U,
	  .flags = MODBUS_REG_ACCESS_RW },  /* RTC cal month<<8|day */
	/* RTC calibration time (HHMM); 0x0000 = 00:00 valid, 0xFFFF = unset */
	HOLDING_ROW(3U, 0xFFFFU),
	{ .name = "H4", .addr = HOLDING_REG_POWER_ON_TIME, .default_value = 0U,
	  .flags = MODBUS_REG_ACCESS_RW_PERSISTENT },  /* user power-on time */
	{ .name = "H5", .addr = HOLDING_REG_POWER_OFF_TIME, .default_value = 0U,
	  .flags = MODBUS_REG_ACCESS_RW_PERSISTENT },  /* user power-off time */
	HOLDING_ROW(6U, 0U),   /* system status: 1 normal / 2 sleep / 3 error */
	HOLDING_ROW(7U, 0U),
	HOLDING_ROW(8U, 0U),
	HOLDING_ROW(9U, 0U),
	HOLDING_ROW(10U, 0U),
	HOLDING_ROW(11U, 0U),
	HOLDING_ROW(12U, 0U),
	HOLDING_ROW(13U, 0U),
	HOLDING_ROW(14U, 0U),
	HOLDING_ROW(15U, 0U),
	HOLDING_ROW(16U, 0U),
	HOLDING_ROW(17U, 0U),
	HOLDING_ROW(18U, 0U),
	HOLDING_ROW(19U, 0U),
	HOLDING_ROW(20U, 0U),
	HOLDING_ROW(21U, 0U),
	HOLDING_ROW(22U, 0U),
	HOLDING_ROW(23U, 0U),
	HOLDING_ROW(24U, 0U),
	HOLDING_ROW(25U, 0U),
	HOLDING_ROW(26U, 0U),
	HOLDING_ROW(27U, 0U),
	HOLDING_ROW(28U, 0U),
	HOLDING_ROW(29U, 0U),
	HOLDING_ROW(30U, 0U),
	HOLDING_ROW(31U, 0U),
	HOLDING_ROW(32U, 0U),
	HOLDING_ROW(33U, 0U),
	HOLDING_ROW(34U, 0U),
	HOLDING_ROW(35U, 0U),
	HOLDING_ROW(36U, 0U),
	HOLDING_ROW(37U, 0U),
	HOLDING_ROW(38U, 0U),
	HOLDING_ROW(39U, 0U),
	HOLDING_ROW(40U, 0U),
	HOLDING_ROW(41U, 0U),
	HOLDING_ROW(42U, 0U),
	HOLDING_ROW(43U, 0U),
	HOLDING_ROW(44U, 0U),
	HOLDING_ROW(45U, 0U),
	HOLDING_ROW(46U, 0U),
	HOLDING_ROW(47U, 0U),
	HOLDING_ROW(48U, 0U),
	HOLDING_ROW(49U, 0U),
};

static struct modbus_data_model_table app_register_map = {
	.coils = coil_table,
	.coil_count = ARRAY_SIZE(coil_table),
	.coil_address_size = CAR_MODBUS_COIL_ADDRESS_SIZE,
	.inputs = input_register_table,
	.input_count = ARRAY_SIZE(input_register_table),
	.input_address_size = CAR_MODBUS_INPUT_ADDRESS_SIZE,
	.holdings = holding_register_table,
	.holding_count = ARRAY_SIZE(holding_register_table),
	.holding_address_size = CAR_MODBUS_HOLDING_ADDRESS_SIZE,
};

static void car_register_set_input_default(uint16_t addr, uint16_t value)
{
	for (size_t i = 0U; i < ARRAY_SIZE(input_register_table); i++) {
		if (input_register_table[i].addr == addr) {
			input_register_table[i].default_value = value;
			return;
		}
	}
}

static uint8_t parse_dec2(const char *text)
{
	if (text[0] < '0' || text[0] > '9' ||
	    text[1] < '0' || text[1] > '9') {
		return 0U;
	}
	return (uint8_t)((text[0] - '0') * 10U + (text[1] - '0'));
}

static uint8_t build_month(void)
{
	static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";

	for (size_t i = 0U; i < 12U; i++) {
		if (strncmp(&months[i * 3U], __DATE__, 3U) == 0) {
			return (uint8_t)(i + 1U);
		}
	}
	return 0U;
}

static uint8_t build_day(void)
{
	uint8_t tens = __DATE__[4] == ' ' ? 0U : (uint8_t)(__DATE__[4] - '0');

	return (uint8_t)(tens * 10U + (uint8_t)(__DATE__[5] - '0'));
}

static void car_register_update_static_info(void)
{
	/* Version fields, same encoding as the old firmware. */
	car_register_set_input_default(INPUT_REG_HARDWARE_VERSION_HIGH,
				       HARDWARE_VERSION_MAJOR);
	car_register_set_input_default(INPUT_REG_HARDWARE_VERSION_LOW,
		(uint16_t)(HARDWARE_VERSION_MINOR * 10U + HARDWARE_VERSION_PATCH));
	car_register_set_input_default(INPUT_REG_SOFTWARE_VERSION_HIGH,
				       APP_VERSION_MAJOR);
	car_register_set_input_default(INPUT_REG_SOFTWARE_VERSION_LOW,
		(uint16_t)(APP_VERSION_MINOR * 10U + APP_PATCHLEVEL));

	/* Compile time MMDD / HHMM (decimal), like set_system_info_to_input_regs. */
	car_register_set_input_default(INPUT_REG_SYSTEM_COMPILE_TIME_H,
		(uint16_t)(build_month() * 100U + build_day()));
	car_register_set_input_default(INPUT_REG_SYSTEM_COMPILE_TIME_L,
		(uint16_t)(parse_dec2(&__TIME__[0]) * 100U +
			   parse_dec2(&__TIME__[3])));
}

#if defined(CONFIG_MODBUS_TCP_SERVER)
static int adapter_coil_read(uint16_t addr, bool *value, void *user_data)
{
	ARG_UNUSED(user_data);
	return modbus_data_model_read_coil(addr, value);
}

static int adapter_coil_write(uint16_t addr, bool value, void *user_data)
{
	ARG_UNUSED(user_data);
	return modbus_data_model_write_coil(addr, value);
}

static int adapter_input_read(uint16_t addr, uint16_t *value, void *user_data)
{
	ARG_UNUSED(user_data);
	return modbus_data_model_read_input(addr, value);
}

static int adapter_holding_read(uint16_t addr, uint16_t *value, void *user_data)
{
	ARG_UNUSED(user_data);
	return modbus_data_model_read_holding(addr, value);
}

static int adapter_holding_write(uint16_t addr, uint16_t value,
				 void *user_data)
{
	ARG_UNUSED(user_data);
	return modbus_data_model_write_holding(addr, value);
}

static const struct modbus_tcp_server_callbacks adapter_callbacks = {
	.coil_read = adapter_coil_read,
	.coil_write = adapter_coil_write,
	.input_read = adapter_input_read,
	.holding_read = adapter_holding_read,
	.holding_write = adapter_holding_write,
};
#endif /* CONFIG_MODBUS_TCP_SERVER */

static int car_modbus_app_init(void)
{
	int err;

	car_register_update_static_info();

	err = modbus_data_model_register_table(&app_register_map);
	if (err != 0) {
		return err;
	}

	err = modbus_data_model_init();
	if (err != 0) {
		return err;
	}

#if defined(CONFIG_MODBUS_DATA_MODEL_STORE_FLASH)
	err = car_modbus_store_init();
	if (err != 0) {
		return err;
	}
#endif

#if defined(CONFIG_MODBUS_TCP_SERVER)
	err = modbus_tcp_server_register_callbacks(&adapter_callbacks, NULL);
	if (err != 0) {
		LOG_ERR("Failed to register Modbus TCP callbacks: %d", err);
		return err;
	}
#endif

	LOG_INF("Car Modbus register app ready");
	return 0;
}

SYS_INIT(car_modbus_app_init, APPLICATION, 90);
