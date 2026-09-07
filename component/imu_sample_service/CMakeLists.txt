add_library(imu_sample_service INTERFACE)

target_include_directories(imu_sample_service INTERFACE .)
target_link_libraries(imu_sample_service INTERFACE zephyr_interface)

if(CONFIG_IMU_SAMPLE_SERVICE)
	add_library(imu_sample_service_obj OBJECT)
	add_dependencies(imu_sample_service_obj zephyr_generated_headers)
	target_include_directories(imu_sample_service_obj PUBLIC .)
	target_link_libraries(imu_sample_service_obj PUBLIC zephyr_interface)

	target_sources(imu_sample_service_obj PRIVATE imu_sample_service.c)

	if(CONFIG_IMU_BACKEND_WIT_SINAT_MODBUS)
		target_sources(imu_sample_service_obj PRIVATE
			imu_backend_wit_sinat_modbus.c)
	endif()

	target_sources(imu_sample_service INTERFACE
		$<TARGET_OBJECTS:imu_sample_service_obj>
	)
endif()
