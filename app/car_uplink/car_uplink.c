/*
 * External uplink monitor for the industrial-PC share topology.
 *
 * The car can be powered while the industrial PC is off. If the Ethernet
 * carrier remains up through a switch, network_manager_service still reports
 * local IPv4 ready although the share gateway is gone. This monitor probes
 * the default IPv4 gateway with its own ICMP context and exposes a stable
 * gate for MQTT and other Internet-facing functions.
 *
 * CCTV and bridge probes remain separate in car_supervisor: each uses its
 * own net_icmp_ctx, reply semaphore, target address and sequence counter.
 */

#include "car_uplink.h"

#include <errno.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/icmp.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "network_manager_service.h"

LOG_MODULE_REGISTER(car_uplink, CONFIG_LOG_DEFAULT_LEVEL);

static atomic_t uplink_state =
	ATOMIC_INIT((atomic_val_t)CAR_UPLINK_LOCAL_DOWN);
static struct k_thread uplink_thread;
static K_KERNEL_STACK_MEMBER(uplink_stack,
				    CONFIG_APP_CAR_UPLINK_THREAD_STACK_SIZE);

#if defined(CONFIG_APP_CAR_UPLINK_GATEWAY_PROBE)
static struct net_icmp_ctx uplink_icmp_ctx;
static struct net_sockaddr_in uplink_icmp_target;
static K_SEM_DEFINE(uplink_icmp_reply_sem, 0, 1);
static bool uplink_icmp_initialized;
static uint16_t uplink_icmp_sequence;

static enum net_verdict uplink_icmp_reply_handler(
	struct net_icmp_ctx *ctx, struct net_pkt *pkt,
	struct net_icmp_ip_hdr *ip_hdr, struct net_icmp_hdr *icmp_hdr,
	void *user_data)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(pkt);
	ARG_UNUSED(icmp_hdr);
	ARG_UNUSED(user_data);

	if (ip_hdr == NULL || ip_hdr->family != AF_INET ||
	    ip_hdr->ipv4 == NULL) {
		return NET_CONTINUE;
	}

	/*
	 * CCTV (192.168.61.52) and bridge (192.168.61.62) replies are consumed
	 * by car_supervisor's context. Only the share gateway belongs here.
	 */
	if (!net_ipv4_addr_cmp_raw(ip_hdr->ipv4->src,
				   uplink_icmp_target.sin_addr.s4_addr)) {
		return NET_CONTINUE;
	}

	k_sem_give(&uplink_icmp_reply_sem);
	return NET_OK;
}

static int uplink_icmp_init(void)
{
	int ret;

	if (uplink_icmp_initialized) {
		return 0;
	}

	ret = net_icmp_init_ctx(&uplink_icmp_ctx, AF_INET,
				NET_ICMPV4_ECHO_REPLY, 0,
				uplink_icmp_reply_handler);
	if (ret == 0) {
		uplink_icmp_initialized = true;
	}

	return ret;
}

static int uplink_gateway_probe(void)
{
	struct net_if *iface = net_if_get_default();
	struct net_in_addr gateway;
	struct net_icmp_ping_params params = {
		.identifier = 0xCA52U,
		.sequence = ++uplink_icmp_sequence,
		.data_size = 16U,
	};
	int ret;

	if (iface == NULL) {
		return -ENODEV;
	}

	gateway = net_if_ipv4_get_gw(iface);
	if (net_ipv4_is_addr_unspecified(&gateway)) {
		return -ENETUNREACH;
	}

	uplink_icmp_target.sin_family = AF_INET;
	uplink_icmp_target.sin_port = 0;
	net_ipaddr_copy(&uplink_icmp_target.sin_addr, &gateway);

	ret = uplink_icmp_init();
	if (ret != 0) {
		return ret;
	}

	while (k_sem_take(&uplink_icmp_reply_sem, K_NO_WAIT) == 0) {
	}

	ret = net_icmp_send_echo_request(
		&uplink_icmp_ctx, NULL,
		(struct net_sockaddr *)&uplink_icmp_target, &params, NULL);
	if (ret != 0) {
		return ret;
	}

	if (k_sem_take(&uplink_icmp_reply_sem,
		       K_MSEC(CONFIG_APP_CAR_UPLINK_PROBE_TIMEOUT_MS)) != 0) {
		return -ETIMEDOUT;
	}

	return 0;
}
#endif /* CONFIG_APP_CAR_UPLINK_GATEWAY_PROBE */

static void uplink_set_state(enum car_uplink_state next)
{
	enum car_uplink_state prev =
		(enum car_uplink_state)atomic_get(&uplink_state);

	if (prev == next) {
		return;
	}

	atomic_set(&uplink_state, (atomic_val_t)next);
	LOG_INF("uplink state %s -> %s", car_uplink_state_name(prev),
		car_uplink_state_name(next));
}

static void car_uplink_thread(void *p1, void *p2, void *p3)
{
	uint8_t success_count = 0U;
	uint8_t failure_count = 0U;
	int64_t settle_until_ms = 0;
	int64_t next_probe_ms = 0;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (true) {
		int64_t now_ms = k_uptime_get();

		if (!network_manager_service_is_ready()) {
			success_count = 0U;
			failure_count = 0U;
			settle_until_ms = 0;
			next_probe_ms = now_ms + 1000;
			uplink_set_state(CAR_UPLINK_LOCAL_DOWN);
			k_sleep(K_MSEC(200));
			continue;
		}

		if (atomic_get(&uplink_state) == CAR_UPLINK_LOCAL_DOWN) {
			success_count = 0U;
			failure_count = 0U;
			settle_until_ms = 0;
			next_probe_ms = now_ms;
			uplink_set_state(CAR_UPLINK_HOST_DOWN);
		}

#if defined(CONFIG_APP_CAR_UPLINK_GATEWAY_PROBE)
		if (now_ms < next_probe_ms) {
			int64_t sleep_ms = MIN(200, next_probe_ms - now_ms);

			k_sleep(K_MSEC(sleep_ms));
			continue;
		}

		const int probe_ret = uplink_gateway_probe();
		const bool probe_ok = (probe_ret == 0);
		enum car_uplink_state state =
			(enum car_uplink_state)atomic_get(&uplink_state);

		now_ms = k_uptime_get();
		if (probe_ok) {
			failure_count = 0U;
			success_count++;

			if (state == CAR_UPLINK_HOST_DOWN &&
			    success_count >=
				    CONFIG_APP_CAR_UPLINK_SUCCESS_THRESHOLD) {
				settle_until_ms =
					now_ms +
					CONFIG_APP_CAR_UPLINK_RECOVERY_SETTLE_MS;
				uplink_set_state(
					CAR_UPLINK_HOST_STABILIZING);
				state = CAR_UPLINK_HOST_STABILIZING;
			}

			if (state == CAR_UPLINK_HOST_STABILIZING &&
			    now_ms >= settle_until_ms) {
				uplink_set_state(CAR_UPLINK_HOST_UP);
				state = CAR_UPLINK_HOST_UP;
			}
		} else {
			success_count = 0U;
			if (failure_count < UINT8_MAX) {
				failure_count++;
			}

			if (state == CAR_UPLINK_HOST_STABILIZING ||
			    (state == CAR_UPLINK_HOST_UP &&
			     failure_count >=
				     CONFIG_APP_CAR_UPLINK_FAILURE_THRESHOLD)) {
				LOG_WRN("industrial-PC gateway unreachable (%d), "
					"pause MQTT retries", probe_ret);
				uplink_set_state(CAR_UPLINK_HOST_DOWN);
				state = CAR_UPLINK_HOST_DOWN;
				failure_count = 1U;
			} else if (state == CAR_UPLINK_HOST_DOWN &&
				   failure_count == 1U) {
				LOG_WRN_RATELIMIT("industrial-PC gateway probe "
						  "failed: %d", probe_ret);
			}
		}

		state = (enum car_uplink_state)atomic_get(&uplink_state);
		next_probe_ms =
			now_ms +
			((state == CAR_UPLINK_HOST_UP ||
			  state == CAR_UPLINK_HOST_STABILIZING) ?
				 CONFIG_APP_CAR_UPLINK_PROBE_PERIOD_MS :
				 CONFIG_APP_CAR_UPLINK_DOWN_PROBE_PERIOD_MS);
#else
		uplink_set_state(CAR_UPLINK_HOST_UP);
		k_sleep(K_MSEC(500));
#endif
	}
}

enum car_uplink_state car_uplink_get_state(void)
{
	return (enum car_uplink_state)atomic_get(&uplink_state);
}

bool car_uplink_is_local_ready(void)
{
	return car_uplink_get_state() != CAR_UPLINK_LOCAL_DOWN;
}

bool car_uplink_is_host_ready(void)
{
	return car_uplink_get_state() == CAR_UPLINK_HOST_UP;
}

const char *car_uplink_state_name(enum car_uplink_state state)
{
	switch (state) {
	case CAR_UPLINK_LOCAL_DOWN:
		return "local_down";
	case CAR_UPLINK_HOST_DOWN:
		return "host_down";
	case CAR_UPLINK_HOST_STABILIZING:
		return "host_stabilizing";
	case CAR_UPLINK_HOST_UP:
		return "host_up";
	default:
		return "unknown";
	}
}

static int car_uplink_init(void)
{
	k_thread_create(&uplink_thread, uplink_stack,
			K_KERNEL_STACK_SIZEOF(uplink_stack),
			car_uplink_thread, NULL, NULL, NULL,
			CONFIG_APP_CAR_UPLINK_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&uplink_thread, "car_uplink");

	LOG_INF("industrial-PC uplink monitor ready");
	return 0;
}

SYS_INIT(car_uplink_init, APPLICATION, 95);
