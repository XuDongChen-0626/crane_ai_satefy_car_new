#ifndef APP_OTA_HTTP_H_
#define APP_OTA_HTTP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_HTTP_URL_MAX 256U
#define OTA_HTTP_HASH_MAX 9U
#define OTA_HTTP_VERSION_MAX 32U
#define OTA_HTTP_MESSAGE_MAX 96U
#define OTA_HTTP_REQUEST_ID_MAX 256U

struct ota_http_download_request {
	char url[OTA_HTTP_URL_MAX];
	char request_id[OTA_HTTP_REQUEST_ID_MAX];
	uint32_t ota_lock_token;
};

struct ota_http_result {
	char request_id[OTA_HTTP_REQUEST_ID_MAX];
	int err;
	int http_status;
	uint32_t body_size;
	uint32_t image_size;
	char version[OTA_HTTP_VERSION_MAX];
	char hash[OTA_HTTP_HASH_MAX];
	char message[OTA_HTTP_MESSAGE_MAX];
};

/*
 * Queue one HTTP firmware download. Only one download may be active at a
 * time. The worker writes the body directly to MCUboot slot1 and never
 * requests a test upgrade or reboots the device.
 */
int ota_http_request_download(const char *url, const char *request_id);

bool ota_http_download_busy(void);

int ota_http_get_result(struct ota_http_result *result, k_timeout_t timeout);

#ifdef __cplusplus
}
#endif

#endif /* APP_OTA_HTTP_H_ */
