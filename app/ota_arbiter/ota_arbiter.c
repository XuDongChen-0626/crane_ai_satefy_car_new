/*
 * Non-blocking OTA step arbiter.
 *
 * Remote MQTT+HTTP OTA and local MCUmgr OTA are peers. Every atomic OTA step
 * tries to acquire this single lock with no waiting. A failure returns -EBUSY
 * immediately and the caller reports that another OTA step is running.
 */

#include "ota_arbiter.h"

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_MCUMGR_MGMT_NOTIFICATION_HOOKS)
#include <zephyr/mgmt/mcumgr/mgmt/callbacks.h>
#endif
#if defined(CONFIG_MCUMGR_GRP_OS)
#include <zephyr/mgmt/mcumgr/grp/os_mgmt/os_mgmt.h>
#endif

LOG_MODULE_REGISTER(ota_arbiter, CONFIG_LOG_DEFAULT_LEVEL);

/* MCUmgr wire protocol image management command IDs. */
#define MCUMGR_IMG_ID_UPLOAD 1U

#if defined(CONFIG_MCUMGR_GRP_IMG_MUTEX)
extern void img_mgmt_reset_upload(void);
#endif

struct ota_step_state {
	bool locked;
	enum ota_arbiter_user user;
	enum ota_arbiter_step step;
	uint32_t token;
	int64_t last_activity_ms;
};

static struct k_spinlock ota_step_spinlock;
static struct ota_step_state state;
static uint32_t next_token;
static uint32_t mcumgr_command_token;

static bool expire_stale_upload_locked(int64_t now_ms)
{
	if (!state.locked ||
	    state.user != OTA_ARBITER_USER_MCUMGR ||
	    state.step != OTA_ARBITER_STEP_DOWNLOAD) {
		return false;
	}

	if (now_ms - state.last_activity_ms >
	    (int64_t)CONFIG_OTA_ARBITER_UPLOAD_TIMEOUT_MS) {
		memset(&state, 0, sizeof(state));
		return true;
	}

	return false;
}

static void reset_expired_upload_state(bool expired)
{
	if (!expired) {
		return;
	}
#if defined(CONFIG_MCUMGR_GRP_IMG_MUTEX)
	img_mgmt_reset_upload();
#else
	ARG_UNUSED(expired);
#endif
}

static void clear_state_locked(void)
{
	memset(&state, 0, sizeof(state));
}

static uint32_t allocate_token_locked(void)
{
	next_token++;
	if (next_token == 0U) {
		next_token = 1U;
	}
	return next_token;
}

int ota_arbiter_try_begin(enum ota_arbiter_user user,
			  enum ota_arbiter_step step, uint32_t *token)
{
	int64_t now_ms = k_uptime_get();
	k_spinlock_key_t key;
	bool expired;

	if (token == NULL || user == 0 || step == 0) {
		return -EINVAL;
	}

	key = k_spin_lock(&ota_step_spinlock);
	expired = expire_stale_upload_locked(now_ms);
	if (state.locked) {
		k_spin_unlock(&ota_step_spinlock, key);
		return -EBUSY;
	}

	state.locked = true;
	state.user = user;
	state.step = step;
	state.token = allocate_token_locked();
	state.last_activity_ms = now_ms;
	*token = state.token;
	k_spin_unlock(&ota_step_spinlock, key);
	reset_expired_upload_state(expired);

	return 0;
}

void ota_arbiter_end(uint32_t token)
{
	k_spinlock_key_t key;

	if (token == 0U) {
		return;
	}

	key = k_spin_lock(&ota_step_spinlock);
	if (state.locked && state.token == token) {
		clear_state_locked();
	}
	k_spin_unlock(&ota_step_spinlock, key);
}

bool ota_arbiter_is_locked(void)
{
	int64_t now_ms = k_uptime_get();
	k_spinlock_key_t key;
	bool locked;
	bool expired;

	key = k_spin_lock(&ota_step_spinlock);
	expired = expire_stale_upload_locked(now_ms);
	locked = state.locked;
	k_spin_unlock(&ota_step_spinlock, key);
	reset_expired_upload_state(expired);

	return locked;
}

#if defined(CONFIG_MCUMGR_GRP_IMG) || defined(CONFIG_MCUMGR_GRP_OS)
static int mcumgr_command_prepare(const struct mgmt_evt_op_cmd_arg *cmd)
{
	const bool is_image = cmd->group == MGMT_GROUP_ID_IMAGE;
	const bool is_image_upload = is_image &&
		cmd->op == MGMT_OP_WRITE &&
		cmd->id == MCUMGR_IMG_ID_UPLOAD;
#if defined(CONFIG_MCUMGR_GRP_OS)
	const bool is_os_reset = cmd->group == MGMT_GROUP_ID_OS &&
		cmd->op == MGMT_OP_WRITE &&
		cmd->id == OS_MGMT_ID_RESET;
#else
	const bool is_os_reset = false;
#endif
	enum ota_arbiter_step step;
	uint32_t token;
	int64_t now_ms;
	k_spinlock_key_t key;
	bool expired;
	int ret;

	if (!is_image && !is_os_reset) {
		return 0;
	}

	if (is_image_upload) {
		now_ms = k_uptime_get();
		key = k_spin_lock(&ota_step_spinlock);
		expired = expire_stale_upload_locked(now_ms);
		ret = (!state.locked ||
		       (state.user == OTA_ARBITER_USER_MCUMGR &&
			state.step == OTA_ARBITER_STEP_DOWNLOAD)) ? 0 : -EBUSY;
		k_spin_unlock(&ota_step_spinlock, key);
		reset_expired_upload_state(expired);
		return ret;
	}

	step = is_os_reset ? OTA_ARBITER_STEP_RESET :
		OTA_ARBITER_STEP_OTHER;
	ret = ota_arbiter_try_begin(OTA_ARBITER_USER_MCUMGR, step, &token);
	if (ret == 0) {
		mcumgr_command_token = token;
	}

	return ret;
}

static void mcumgr_command_complete(const struct mgmt_evt_op_cmd_arg *cmd)
{
	const bool retain_for_reset =
#if defined(CONFIG_MCUMGR_GRP_OS)
		cmd->group == MGMT_GROUP_ID_OS &&
		cmd->id == OS_MGMT_ID_RESET &&
		cmd->err == MGMT_ERR_EOK;
#else
		false;
#endif

	if (mcumgr_command_token == 0U) {
		return;
	}

	if (!retain_for_reset) {
		ota_arbiter_end(mcumgr_command_token);
	}
	mcumgr_command_token = 0U;
}
#endif

#if defined(CONFIG_MCUMGR_GRP_IMG) && defined(CONFIG_MCUMGR_GRP_IMG_UPLOAD_CHECK_HOOK)
static int mcumgr_upload_begin(void)
{
	int64_t now_ms = k_uptime_get();
	k_spinlock_key_t key;

	key = k_spin_lock(&ota_step_spinlock);
	(void)expire_stale_upload_locked(now_ms);

	if (!state.locked) {
		state.locked = true;
		state.user = OTA_ARBITER_USER_MCUMGR;
		state.step = OTA_ARBITER_STEP_DOWNLOAD;
		state.token = allocate_token_locked();
		state.last_activity_ms = now_ms;
		k_spin_unlock(&ota_step_spinlock, key);
		return 0;
	}

	if (state.user == OTA_ARBITER_USER_MCUMGR &&
	    state.step == OTA_ARBITER_STEP_DOWNLOAD) {
		state.last_activity_ms = now_ms;
		k_spin_unlock(&ota_step_spinlock, key);
		return 0;
	}

	k_spin_unlock(&ota_step_spinlock, key);
	return -EBUSY;
}

static void mcumgr_upload_touch(void)
{
	int64_t now_ms = k_uptime_get();
	k_spinlock_key_t key;

	key = k_spin_lock(&ota_step_spinlock);
	if (state.locked &&
	    state.user == OTA_ARBITER_USER_MCUMGR &&
	    state.step == OTA_ARBITER_STEP_DOWNLOAD) {
		state.last_activity_ms = now_ms;
	}
	k_spin_unlock(&ota_step_spinlock, key);
}

static void mcumgr_upload_end(void)
{
	k_spinlock_key_t key;

	key = k_spin_lock(&ota_step_spinlock);
	if (state.locked &&
	    state.user == OTA_ARBITER_USER_MCUMGR &&
	    state.step == OTA_ARBITER_STEP_DOWNLOAD) {
		clear_state_locked();
	}
	k_spin_unlock(&ota_step_spinlock, key);
}

static enum mgmt_cb_return image_event_callback(
	uint32_t event, enum mgmt_cb_return prev_status, int32_t *rc,
	uint16_t *group, bool *abort_more, void *data, size_t data_size)
{
	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);
	ARG_UNUSED(data);
	ARG_UNUSED(data_size);

	switch (event) {
	case MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK:
		if (prev_status != MGMT_CB_OK) {
			return prev_status;
		}
		if (mcumgr_upload_begin() != 0) {
			*rc = MGMT_ERR_EBUSY;
			LOG_WRN_RATELIMIT("MCUmgr upload rejected: another OTA step is active");
			return MGMT_CB_ERROR_RC;
		}
		break;
	case MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK_WRITE_COMPLETE:
		mcumgr_upload_touch();
		break;
	case MGMT_EVT_OP_IMG_MGMT_DFU_PENDING:
	case MGMT_EVT_OP_IMG_MGMT_DFU_STOPPED:
		mcumgr_upload_end();
		break;
	default:
		break;
	}

	return prev_status;
}
#endif

#if defined(CONFIG_MCUMGR_SMP_COMMAND_STATUS_HOOKS)
static enum mgmt_cb_return smp_command_callback(
	uint32_t event, enum mgmt_cb_return prev_status, int32_t *rc,
	uint16_t *group, bool *abort_more, void *data, size_t data_size)
{
	const struct mgmt_evt_op_cmd_arg *cmd = data;

	ARG_UNUSED(group);
	ARG_UNUSED(abort_more);

	if (cmd == NULL || data_size != sizeof(*cmd)) {
		return prev_status;
	}

	if (event == MGMT_EVT_OP_CMD_DONE) {
		mcumgr_command_complete(cmd);
		return prev_status;
	}

	if (event != MGMT_EVT_OP_CMD_RECV || prev_status != MGMT_CB_OK) {
		return prev_status;
	}

	if (mcumgr_command_prepare(cmd) != 0) {
		*rc = MGMT_ERR_EBUSY;
		LOG_WRN_RATELIMIT("MCUmgr command rejected: another OTA step is active (group=%u id=%u)",
				  cmd->group, cmd->id);
		return MGMT_CB_ERROR_RC;
	}

	return prev_status;
}
#endif

static int ota_arbiter_init(void)
{
#if defined(CONFIG_MCUMGR_GRP_IMG) && defined(CONFIG_MCUMGR_GRP_IMG_UPLOAD_CHECK_HOOK)
	static struct mgmt_callback image_callback = {
		.callback = image_event_callback,
		.event_id = MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK |
			    MGMT_EVT_OP_IMG_MGMT_DFU_CHUNK_WRITE_COMPLETE |
			    MGMT_EVT_OP_IMG_MGMT_DFU_PENDING |
			    MGMT_EVT_OP_IMG_MGMT_DFU_STOPPED,
	};
#endif
#if defined(CONFIG_MCUMGR_SMP_COMMAND_STATUS_HOOKS)
	static struct mgmt_callback smp_callback = {
		.callback = smp_command_callback,
		.event_id = MGMT_EVT_OP_CMD_RECV |
			    MGMT_EVT_OP_CMD_DONE,
	};
#endif

#if defined(CONFIG_MCUMGR_GRP_IMG) && defined(CONFIG_MCUMGR_GRP_IMG_UPLOAD_CHECK_HOOK)
	mgmt_callback_register(&image_callback);
#endif
#if defined(CONFIG_MCUMGR_SMP_COMMAND_STATUS_HOOKS)
	mgmt_callback_register(&smp_callback);
#endif

	return 0;
}

SYS_INIT(ota_arbiter_init, APPLICATION, 85);