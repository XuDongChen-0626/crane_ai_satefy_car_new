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
add_subdirectory(component/offline_log_service)
add_subdirectory(component/imu_sample_service)

# Car product applications.
add_subdirectory(app/car_modbus)
add_subdirectory(app/car_bms_mppt)
add_subdirectory(app/car_gps)
add_subdirectory(app/car_laser)
add_subdirectory(app/car_supervisor)
add_subdirectory(app/car_imu)
add_subdirectory(app/car_health)

target_include_directories(app PRIVATE
	src
	component/uart_manage
	component/am_modbus
	app/car_modbus
	app/car_bms_mppt
	app/car_gps
	app/car_laser
	app/car_supervisor
	app/car_imu
	app/car_health
)

target_sources(app PRIVATE
	src/main.c
	src/board.c
	src/car_task.c
	src/modbus_rtu_master.c
	src/uart_manage_port.c
	src/osal_zephyr.c
	src/pwr_stm32.c
	component/uart_manage/uart_manage.c
	component/uart_manage/fifo.c
	component/uart_manage/lwrb.c
	component/am_modbus/Modbus.c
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
