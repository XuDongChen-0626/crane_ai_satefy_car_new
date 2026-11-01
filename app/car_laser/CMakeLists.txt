target_sources(app PRIVATE
	car_laser.c
	laser_serial.c
)

target_sources_ifdef(CONFIG_SHELL app PRIVATE
	laser_serial_shell.c
)

