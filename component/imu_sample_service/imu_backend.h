/*
 * imu_backend.h - IMU backend interface (one backend per IMU transport).
 */

#ifndef IMU_BACKEND_H_
#define IMU_BACKEND_H_

#include <stdint.h>

struct imu_backend_sample {
	int16_t roll_raw;
	int16_t pitch_raw;
};

const char *imu_backend_name(void);
int imu_backend_init(void);
int imu_backend_fetch(struct imu_backend_sample *sample);

#endif /* IMU_BACKEND_H_ */
