cmake_minimum_required(VERSION 3.20.0)

# The custom board definition lives inside this repository.
list(APPEND BOARD_ROOT ${CMAKE_CURRENT_SOURCE_DIR})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(craner_ai_safety_car)

# HKCRC reusable Zephyr services (kept as git submodules so that every
# project can be updated independently).
add_subdirectory(module/system_health_service)
add_subdirectory(module/network_manager_service)
add_subdirectory(module/time_manager_service)
add_subdirectory(module/ota_manager_service)
add_subdirectory(module/device_param_server)
add_subdirectory(module/device_identity_service)
add_subdirectory(module/fault_dump_service)
add_subdirectory(module/modbus_data_model)
add_subdirectory(module/modbus_tcp_server)
add_subdirectory(module/imu_sample_service)
add_subdirectory(component/offline_log_service)

# Car product applications.
add_subdirectory(app/car_modbus)
add_subdirectory(app/car_bms_mppt)
add_subdirectory(app/car_rtc)
add_subdirectory(app/car_laser)
add_subdirectory(app/car_supervisor)
add_subdirectory(app/car_imu)
add_subdirectory(app/car_health)
add_subdirectory(app/log_manage_app)
add_subdirectory(app/app_params)
add_subdirectory(app/car_uplink)
add_subdirectory(app/ota_http)
add_subdirectory(app/ota_arbiter)
add_subdirectory(app/car_debug_mqtt)
add_subdirectory(app/car_ota_mqtt)

target_include_directories(app PRIVATE
	src
	app/car_modbus
	app/car_bms_mppt
	app/car_rtc
	app/car_laser
	app/car_supervisor
	app/car_imu
	app/car_health
	app/app_params
	app/car_uplink
	app/ota_http
	app/ota_arbiter
	app/car_debug_mqtt
	app/car_ota_mqtt
)

target_sources(app PRIVATE
	src/main.c
	src/board.c
	src/car_task.c
	src/pwr_stm32.c
)

target_sources_ifdef(CONFIG_CAR_ENABLE_BMS_MPPT app PRIVATE
	src/modbus_rtu_master.c
)

target_link_libraries(app PRIVATE
	system_health_service
	network_manager_service
	time_manager_service
	ota_manager_service
	device_param_server
	device_identity_service
	fault_dump_service
	modbus_data_model
	modbus_tcp_server
	offline_log_service
	imu_sample_service
)

# ---------------------------------------------------------------------------
# MCUboot "swap using move" with an asymmetric slot layout.
#
# The primary slot is one 128 KiB flash sector larger than the secondary slot
# (0xE0000 vs 0xC0000) on purpose: that extra sector is what the move
# algorithm needs to shift the primary image up during a swap, and it is the
# recommended layout in MCUboot's design notes.
#
# Zephyr signs every image with `--slot-size <slot1 size>`, because the signed
# image is normally uploaded into the secondary slot. Its
# `zephyr.signed.confirmed.hex` is therefore padded up to the *slot1* size, so
# the image trailer (magic / image_ok / copy_done) ends up at
# slot0_start + slot1_size. MCUboot reads the primary trailer at
# slot0_start + slot0_size - trailer_size (bootutil uses
# flash_area_get_size() of the primary slot), so flashing that file into slot0
# would leave the image unconfirmed with this layout.
#
# Generate an extra, slot0-sized confirmed image for SWD / production
# flashing. OTA keeps using zephyr.signed.bin (slot1-sized) unchanged.
# ---------------------------------------------------------------------------
if(CONFIG_BOOTLOADER_MCUBOOT AND CONFIG_BUILD_OUTPUT_HEX AND IMGTOOL)
	dt_chosen(flash_node PROPERTY "zephyr,flash")
	dt_nodelabel(slot0_partition NODELABEL "slot0_partition" REQUIRED)
	dt_prop(slot0_size PATH "${slot0_partition}" PROPERTY "reg" INDEX 1 REQUIRED)
	dt_prop(write_block_size PATH "${flash_node}" PROPERTY "write-block-size")

	if(NOT write_block_size)
		set(write_block_size 4)
	endif()

	set(slot0_confirmed_hex
		"${ZEPHYR_BINARY_DIR}/${KERNEL_NAME}.signed.confirmed.slot0.hex")
	set(signing_key "${CONFIG_MCUBOOT_SIGNATURE_KEY_FILE}")
	string(CONFIGURE "${signing_key}" signing_key)

	add_custom_target(slot0_confirmed_hex ALL
		COMMAND
			${PYTHON_EXECUTABLE} ${IMGTOOL} sign
			--version ${CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION}
			--header-size ${CONFIG_ROM_START_OFFSET}
			--slot-size ${slot0_size}
			--align ${write_block_size}
			--key "${signing_key}"
			--pad --confirm
			"${ZEPHYR_BINARY_DIR}/${KERNEL_NAME}.hex"
			"${slot0_confirmed_hex}"
		DEPENDS zephyr_final "${signing_key}"
		COMMENT "Generating slot0 confirmed image: ${slot0_confirmed_hex}"
		VERBATIM)
endif()
