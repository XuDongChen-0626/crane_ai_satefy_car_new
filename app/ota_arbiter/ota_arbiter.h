#ifndef APP_OTA_ARBITER_H_
#define APP_OTA_ARBITER_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum ota_arbiter_user {
	OTA_ARBITER_USER_REMOTE = 1,
	OTA_ARBITER_USER_MCUMGR,
};

enum ota_arbiter_step {
	OTA_ARBITER_STEP_DOWNLOAD = 1,
	OTA_ARBITER_STEP_TEST,
	OTA_ARBITER_STEP_RESET,
	OTA_ARBITER_STEP_CONFIRM,
	OTA_ARBITER_STEP_INFO,
	OTA_ARBITER_STEP_OTHER,
};

/*
 * Try to reserve the single OTA step lock. The call never waits.
 * On success, *token identifies the reservation for ota_arbiter_end().
 */
int ota_arbiter_try_begin(enum ota_arbiter_user user,
			  enum ota_arbiter_step step, uint32_t *token);
void ota_arbiter_end(uint32_t token);
bool ota_arbiter_is_locked(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_OTA_ARBITER_H_ */