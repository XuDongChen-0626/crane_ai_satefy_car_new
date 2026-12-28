# module/ 目录子模块详细介绍

> 适用范围：craner_ai_safety_car（STM32H743ZIT6，Zephyr 4.4.1）
> 生成日期：2026-09-06

## 0. 总览

`module/` 下的每个目录都是一个独立可复用的 Zephyr service 子模块，同时也是 Git submodule（来源：HKCRC 公共仓库，见根目录 `.gitmodules`）。它们遵循统一的组织约定：

```text
module/<name>/
  CMakeLists.txt         构建接入，通常提供 INTERFACE + OBJECT 两个 target
  Kconfig                模块自己的配置项
  <name>.conf            推荐/依赖的 Zephyr 配置片段（供统一收集 conf 的工程使用）
  README.md              模块说明
  <name>.h / <name>.c    公共头与实现（内部实现可能拆成多个 .c/.h）
  VERSION                模块版本
```

公共约定：

- 以 `CONFIG_<模块名>_SERVICE` 之类的 Kconfig 开关控制是否编译；关闭时不会引入运行时代码（`target_sources_ifdef`）。
- 对外 CMake target 一般叫模块名（如 `time_manager_service`），内部源码编译进 `<name>_obj`，产品工程只需 `add_subdirectory()` 并 `target_link_libraries(app PRIVATE <name>)`。
- 模块自带的 `.conf` 不会在本工程被自动收集；本工程把需要的配置显式写在根目录 `prj.conf` 中。
- 模块只提供“通用机制”，产品业务（寄存器表、事件表、参数表、策略）保留在 app/、src/ 或 component/ 中。

### 模块清单与当前工程状态

| 子模块 | 定位 | 本工程状态 | 当前主要使用者 |
| --- | --- | --- | --- |
| [system_health_service](../module/system_health_service/README.md) | 系统健康事件监督、降级/重启/喂狗策略 | 已链接，`CONFIG_SYS_HEALTH_SERVICE=n`（默认关闭，预留） | 暂无 |
| [network_manager_service](../module/network_manager_service/README.md) | 以太网 IPv4 启动策略（DHCP/静态/救援 IP） | 启用 | 离线日志（网络事件） |
| [time_manager_service](../module/time_manager_service/README.md) | 统一可信时间（RTC/NTP/BootTick） | 启用 | 离线日志、日志时间戳 |
| [ota_manager_service](../module/ota_manager_service/README.md) | MCUboot 镜像 test/confirm/reset 与回滚保护 | 启用 | Shell/运维，离线日志观察 OTA 状态 |
| [device_param_server](../module/device_param_server/README.md) | 设备参数注册/修改/持久化（Settings/ZMS） | 已链接但 `CONFIG_DEVICE_PARAM_SERVER` 未启用 | 暂无 |
| [device_identity_service](../module/device_identity_service/README.md) | 基于硬件 UID 生成设备身份/MAC/hostname | 启用 | 离线日志文件头、设备身份事件 |
| [fault_dump_service](../module/fault_dump_service/README.md) | 复位原因、致命记录、native coredump 封装 | 启用 | 离线日志（复位原因/致命记录） |
| [modbus_data_model](../module/modbus_data_model/README.md) | Modbus 寄存器数据模型（表驱动、可选持久化） | 启用（持久化 store 未开） | car_supervisor/car_laser/car_bms_mppt/car_modbus 等 |
| [modbus_tcp_server](../module/modbus_tcp_server/README.md) | Modbus TCP 502 服务（RAW ADU 桥接） | 启用 | car_modbus_app（桥接到数据模型） |

### 依赖关系概览

```text
                           ┌────────────────────────────┐
                           │     car_modbus_app.c       │
                           │  (产品寄存器表 + 桥接)      │
                           └──────┬─────────────┬───────┘
                                  │             │
                         ┌────────▼────┐  ┌─────▼──────────┐
                         │modbus_data  │  │modbus_tcp_server│
                         │model(寄存器) │  │(TCP/RAW ADU)   │
                         └─────────────┘  └────────────────┘

   device_identity_service ──可选──▶ device_param_server (Settings/ZMS)
   time_manager_service   ──NTP──▶ network_manager_service 提供的网络
   fault_dump_service     ──原生 coredump──▶ Flash coredump 分区
   ota_manager_service    ──MCUboot img manager + MQTT/HTTP OTA app──▶ slot0/slot1
   system_health_service  ──可选后端──▶ watchdog / GPIO LED / reboot / ICMP

   （工程新增的 component/offline_log_service 会同时依赖
     time_manager / network_manager / device_identity / fault_dump 四个模块）
```

---

## 1. system_health_service —— 系统健康服务

### 1.1 定位

可移植的系统健康监督模块：注册健康事件 → 业务周期性“报活” → 超过 `offline_timeout_ms` 判定离线 → 离线超过 `action_delay_ms` 触发动作（降级/重启/停止喂狗/回调）。

模块不定义产品事件 ID，也不判断业务成败；产品通过 `sys_health_event_report()` 上报“我活着”，由模块统一判定。

### 1.2 目录结构与职责

```text
system_health_service.c      初始化、时间源、基础查询、ICMP fallback
system_health_event.c        事件注册/启停/报活/查询
system_health_action.c       动作回调、降级/重启/停止喂狗请求
system_health_state.c        内置系统保护事件、周期巡检线程、离线状态机
icmp_probe.c                 网关/目标 ICMP 探测
stack_usage_check.c          线程栈用量检查
led_indicator_backend.c      心跳 LED/事件闪烁
watchdog_feed_backend.c      看门狗喂狗后端（可停止喂狗）
reboot_action_backend.c      重启动作后端
scheduled_reboot_policy.c    计划重启策略
system_health_shell.c        health shell
```

### 1.3 公共 API 要点

```c
sys_health_event_register(table, count);      // 注册产品事件表
sys_health_event_report(event);               // 业务报活
sys_health_event_enable/disable(event);
sys_health_event_set(event, offline);          // 手动置离线/在线（测试用）
sys_health_event_is_offline(event);
sys_health_action_request(mask, source_event, ...); // 触发动作
sys_health_action_callback_register(...);
sys_health_action_handler_register(action_mask, ...);
sys_health_protect_set(source_event);          // 进入系统保护状态
sys_health_watchdog_feed_stop_is_requested();
```

### 1.4 常用 Kconfig

```conf
CONFIG_SYS_HEALTH_SERVICE=y
CONFIG_SYS_HEALTH_SERVICE_SHELL=y
CONFIG_SYS_HEALTH_MAX_EVENTS=16
CONFIG_SYS_HEALTH_CHECK_INTERVAL_MS=100
CONFIG_SYS_HEALTH_WATCHDOG_FEED_BACKEND=y   # 需要 CONFIG_WATCHDOG
CONFIG_SYS_HEALTH_LED_INDICATOR_BACKEND=y   # 需要 GPIO + heartbeat-led 别名
CONFIG_SYS_HEALTH_REBOOT_ACTION_BACKEND=y   # 需要 CONFIG_REBOOT
CONFIG_SYS_HEALTH_ICMP_PROBE=y              # 需要 NET_IPV4/ICMP
```

### 1.5 Shell

`health status / events / event <id> / stats / enable / disable / protect / probes`；LED 后端另注册 `health_led ...`。

### 1.6 本工程状态

- 根 CMakeLists 已 `add_subdirectory` 并链接，但 `prj.conf` 中 `CONFIG_SYS_HEALTH_SERVICE=n`，即当前固件没有启用其巡检线程。
- 当前看门狗喂狗由 `src/main.c` 的独立 `WdtFeed` 线程实现；如需升级为“事件驱动的有条件喂狗”，可以启用本模块并注册产品健康事件（见 docs 中离线日志/看门狗相关说明）。
- 启用时板级 DTS 需要提供 `watchdog0`、`heartbeat-led` 等别名；当前 DTS 已具备 `watchdog0` 与 `heartbeat_led`。

---

## 2. network_manager_service —— 网络启动策略

### 2.1 定位

统一的 IPv4 网络启动模块：负责默认接口 carrier 等待、DHCPv4 获取、DHCP 超时后的“救援 IP”以及状态对外暴露。

### 2.2 目录结构

```text
network_manager_service.c            核心状态机
network_manager_service_event.c      事件回调分发
network_manager_service_status.c     状态快照
network_manager_service_stats.c      统计（可选）
```

### 2.3 公共 API 要点

```c
bool network_manager_service_is_ready(void);
void network_manager_service_get_status(struct network_manager_service_status *out);
int  network_manager_service_get_stats(struct network_manager_service_stats *out);
int  network_manager_service_register_callback(cb, user_data);
```

事件类型（`enum network_manager_service_event`）：
`CARRIER_ON/OFF`、`IPV4_READY/LOST`、`DHCP_BOUND`、`RESCUE_APPLIED/REMOVED`、`ERROR`。

### 2.4 常用 Kconfig

```conf
CONFIG_NETWORK_MANAGER_SERVICE=y
CONFIG_NETWORK_MANAGER_DHCP_ENABLE=y          # DHCP；n 时使用静态地址
CONFIG_NETWORK_DHCP_RESCUE_ENABLE=y
CONFIG_NETWORK_DHCP_RESCUE_TIMEOUT_MS=60000
CONFIG_NETWORK_MANAGER_SERVICE_EVENT_CALLBACKS=y
CONFIG_NETWORK_MANAGER_SERVICE_STATS=y
```

### 2.5 本工程状态

- `prj.conf` 启用 DHCP 模式（`CONFIG_NETWORK_MANAGER_DHCP_ENABLE=y`）、事件回调和统计。
- 本模块不提供 shell；现场用 Zephyr 原生命令 `net iface / net ipv4 / net stats` 查看。
- 当前消费方：`component/offline_log_service` 注册了网络事件回调，把 carrier/DHCP/IPv4/rescue 等状态变化写入离线日志。

---

## 3. time_manager_service —— 时间管理服务

### 3.1 定位

统一管理多个时间源（BootTick/RTC/NTP/GPS 预留），维护每个源的可信状态与不确定度，向外提供“当前最佳可信 UTC 时间”，避免各业务自行判断时间。

### 3.2 目录结构

```text
time_manager_service.c           核心源管理/选源/回调
time_format.c                    本地时区 ISO8601 格式化（可选）
time_source_ntp.c                NTP/SNTP 源
time_source_rtc.c                RTC 源（通用）
rtc_backend_inside_rtc.c         片内 RTC 后端
rtc_backend_rx8025t.c            外置 RX8025T 后端（I2C）
rtc_trust_store.c                RTC 可信记录（BBRAM）
```

### 3.3 公共 API 要点

```c
bool time_manager_has_trusted_time(void);
enum time_source_id time_manager_get_active_source(void);
int  time_manager_get_utc_ms(int64_t *utc_ms);
int  time_manager_get_source(id, snapshot);
int  time_manager_update_source(id, utc_ms, uncertainty, trusted, err);
int  time_manager_correct_from_source(id);
int  time_manager_format_current_local_iso8601(buf, len);
int  time_manager_format_local_iso8601_from_utc_ms(utc_ms, buf, len);
int  time_manager_register_trusted_time_callback(cb, user_data);
```

### 3.4 常用 Kconfig

```conf
CONFIG_TIME_MANAGER_SERVICE=y
CONFIG_TIME_SYNC_ZEPHYR_REALTIME=y           # 同步到 Zephyr realtime clock
CONFIG_TIME_SOURCE_NTP=y                     # 需要 CONFIG_SNTP/DNS
CONFIG_TIME_SOURCE_RTC=y
CONFIG_TIME_RTC_BACKEND_INSIDE_RTC=y         # 片内 RTC
CONFIG_TIME_RTC_TRUST_STORE=y                # 需要 BBRAM，防“未初始化 RTC 被误用”
CONFIG_TIME_RTC_WRITE_ON_NTP_SYNC=y          # NTP 成功后回写 RTC
CONFIG_TIME_LOCAL_FORMAT=y
CONFIG_TIME_LOCAL_TIMEZONE_OFFSET_MINUTES=480  # UTC+8
```

### 3.5 Shell

`time now`、`time sources`、`ntp sync`；启用 RTC 后另有 `rtc status / read / write <unix_s>`。

### 3.6 本工程状态

- 已启用，配置为 NTP + 片内 RTC + BBRAM 信任记录 + UTC+8。
- 首次出厂没有可信 RTC 时，NTP 成功后自动回写 RTC；之后冷启动可由 RTC 直接提供可信时间。
- 当前消费方：离线日志（文件名日期、事件时间戳、`TIME_SYNC` 迁移）。
- 板级 DTS 的 `zephyr,dtcm`/RTC/BBRAM 已配置；外置 RX8025T 后端未启用。

---

## 4. ota_manager_service —— MCUboot 镜像管理

### 4.1 定位

围绕 MCUboot 提供镜像状态查询、`image test/confirm/reset` 与“未确认镜像超时回滚保护”。本工程通过 `app/ota_http` 和 `app/car_ota_mqtt` 实现 MQTT 控制、HTTP 下载到 slot1 的远程 OTA。

### 4.2 公共 API 要点

```c
int ota_manager_get_image_info(uint8_t slot, struct ota_manager_image_info *info);
int ota_manager_find_image_by_hash(const char *hash_prefix, info);
int ota_manager_request_image_test(const char *hash_prefix);
int ota_manager_confirm_current_image(void);
int ota_manager_confirm_image(const char *hash_prefix);
int ota_manager_reset(void);
```

状态位：`OTA_MANAGER_IMAGE_STATE_ACTIVE / CONFIRMED / PENDING`。

### 4.3 常用 Kconfig

```conf
CONFIG_OTA_MANAGER_SERVICE=y
CONFIG_OTA_MANAGER_SERVICE_TEST_TIMEOUT_S=3600
# 依赖：MCUBOOT_IMG_MANAGER、REBOOT、FLASH/FLASH_MAP/STREAM_FLASH
```

### 4.4 Shell

`image list`、`image info <hash>`、`image test <hash>`、`image confirm [hash]`、`reset`。

### 4.5 本工程状态

- 已启用，`CONFIG_OTA_MANAGER_SERVICE_TEST_TIMEOUT_S=3600`。
- 本工程标准流程为 MQTT `ota_download` → HTTP 写入 slot1 → `ota_test` → `reset` → 启动验证 → `ota_confirm`。
- MCUmgr IMG/OS 组已恢复；UDP 1337 同时支持局域网 OTA 与离线日志下载。
- 远程 MQTT+HTTP OTA 与局域网 MCUmgr OTA 完全对等，通过 `ota_arbiter` 按步骤互斥访问 slot1；拿不到锁立即失败，不抢占、不等待。
- 未确认镜像超时会自动冷复位，由 MCUboot 回滚到旧镜像。
- 离线日志组件通过 MCUboot API/事件观察 test boot、confirm、rollback，并在启动时记录 swap 状态。

---

## 5. device_param_server —— 设备参数服务器

### 5.1 定位

借鉴 ROS Parameter Server 思路的 MCU 内参数服务器：业务模块注册“参数描述表”，统一管理当前值、默认值、脏标记、修改回调与持久化（Zephyr Settings + ZMS）。

### 5.2 参数描述与标志

```c
struct device_param_desc {
    const char *key;          // 如 "motor.pid_p"
    enum device_param_type type;  // BOOL/INT/FLOAT/STRING/ENUM
    const char *default_value;
    const char *range;
    uint32_t flags;
    on_change 回调;
    void *user_data;
};
```

标志：`DEVICE_PARAM_F_READ_ONLY`、`DEVICE_PARAM_F_PERSISTENT`、`DEVICE_PARAM_F_RUNTIME_ONLY`、`DEVICE_PARAM_F_REBOOT_REQUIRED`。

### 5.3 公共 API 要点

```c
int device_param_server_register_table(table, count);
int device_param_server_get(key, buf, len);
int device_param_server_set(key, value);
int device_param_server_save(void);
int device_param_server_reset(key);
int device_param_server_factory_reset(void);
size_t device_param_server_count(void);
```

### 5.4 持久化依赖

```conf
CONFIG_SETTINGS=y
CONFIG_ZMS=y
CONFIG_SETTINGS_ZMS=y
```

板级 DTS 需提供 `chosen { zephyr,settings-partition = ...; }`。

### 5.5 Shell

`param status / list / info / get / set / save / reset / factory_reset`。

### 5.6 本工程状态

- 已链接目标，但 `CONFIG_DEVICE_PARAM_SERVER` 未启用，`device_param_server.c` 不参与编译。
- 当前设备身份参数（`id.company/model/product`）未走参数服务，身份来自 Kconfig 默认值 + 硬件 UID。
- 板级 DTS 已把 `zephyr,settings-partition` 指向 QSPI `param_store`（128 KB）；后续若启用持久化参数，需同步打开 Settings/ZMS 并在该分区落地。

---

## 6. device_identity_service —— 设备身份服务

### 6.1 定位

根据 STM32 96 位唯一 ID 生成统一设备身份：硬件 UID、short_id、long_id、本地管理 MAC、hostname、mDNS 名、MQTT client id，并可把 hostname/MAC 应用到网络栈。

### 6.2 生成规则

```text
hostname       = company-model-product
mdns_name      = hostname.local
mqtt_client_id = model(前2字节) + short_id(4位hex)
short_id       = 硬件UID哈希的前4位hex
```

### 6.3 公共 API 要点

```c
const struct device_identity *device_identity_get_info(void);
device_identity_get_hardware_uid(); device_identity_get_short_id();
device_identity_get_long_id(); device_identity_get_hostname();
device_identity_get_mdns_name(); device_identity_get_mqtt_client_id();
device_identity_get_mac();       // 本地管理 MAC
```

### 6.4 常用 Kconfig

```conf
CONFIG_DEVICE_IDENTITY_SERVICE=y
CONFIG_DEVICE_IDENTITY_DEFAULT_COMPANY/MODEL/PRODUCT="..."
CONFIG_DEVICE_IDENTITY_APPLY_HOSTNAME=y
CONFIG_DEVICE_IDENTITY_APPLY_ETHERNET_MAC=y
CONFIG_DEVICE_IDENTITY_SHELL=y
CONFIG_DEVICE_IDENTITY_USE_PARAM_SERVER=n   # 可选
```

依赖 Zephyr `HWINFO`；MAC/hostname 应用依赖以太网与 `NET_HOSTNAME_ENABLE`。

### 6.5 Shell

`id show`（别名 `device id`）；若启用参数服务还可 `param set id.company ...` 后重启。

### 6.6 本工程状态

- 已启用：生成 hostname、应用 hostname/本地 MAC、注册 shell。
- 本工程 hostname 直接影响设备身份与离线日志文件头，也与设备唯一性（文件上传后区分设备）相关。
- 当前消费方：离线日志启动事件与文件头（product/model/hostname/uid/short id）。

---

## 7. fault_dump_service —— 故障转储服务

### 7.1 定位

面向“崩溃诊断 + 复位原因”的可复用服务：启动时抓取并清复位标志、保存致命记录到 noinit RAM、安装 fatal handler、封装 Zephyr native coredump 的查询/校验/清除/导出。

### 7.2 能力开关

| 能力 | Kconfig |
| --- | --- |
| 致命记录（noinit RAM） | `CONFIG_FAULT_DUMP_SERVICE_FATAL_RECORD` |
| 致命 handler（保存后冷复位） | `CONFIG_FAULT_DUMP_SERVICE_FATAL_HANDLER` |
| 复位原因 | `CONFIG_FAULT_DUMP_SERVICE_RESET_REASON` |
| STM32H7 复位原因后端 | `CONFIG_FAULT_DUMP_SERVICE_RESET_REASON_STM32H7XX` |
| Native coredump 封装 | `CONFIG_FAULT_DUMP_SERVICE_NATIVE_COREDUMP` |
| coredump 导出 | `CONFIG_FAULT_DUMP_SERVICE_NATIVE_COREDUMP_EXPORT` |
| Shell | `CONFIG_FAULT_DUMP_SERVICE_SHELL` |
| 提醒 | `CONFIG_FAULT_DUMP_SERVICE_REMINDER` |

### 7.3 公共 API 要点

```c
fault_dump_service_get_summary(...);                 // 复位原因+结论
fault_dump_service_capture_boot_reset_reason_and_clear();
fault_dump_service_get_boot_reset_reason();
fault_dump_service_format_reset_reason(rsr, buf, len);
fault_dump_service_has_dump(); / get_record(); / clear();
fault_dump_service_get_coredump_status(...);
```

### 7.4 本工程状态

- 已启用：`FATAL_RECORD + FATAL_HANDLER + RESET_REASON(STM32H7XX) + NATIVE_COREDUMP`。
- 配合 Zephyr 原生 coredump flash 后端（`CONFIG_DEBUG_COREDUMP_BACKEND_FLASH_PARTITION=y`），板级 DTS 的 `coredump_partition`（内部 Flash 0x081C0000，128 KB）被使用。
- 模块在 `APPLICATION, 90` 初始化并抓复位原因；`faultdump` shell 在本工程关闭（避免额外体积）。
- 当前消费方：离线日志在启动时记录 `boot reset class/reason/conclusion`，并上报上一份致命记录。

---

## 8. modbus_data_model —— Modbus 寄存器数据模型

### 8.1 定位

线程安全的 Modbus 数据模型：统一管理 coils / input registers / holding registers 的地址读写与按名字读写，提供可选延迟持久化。产品寄存器表由产品提供，模块不绑定具体地址含义。

### 8.2 目录结构

```text
modbus_data_model.c              核心读写/表注册
modbus_data_model_types.h        寄存器结构、权限/持久化标志
modbus_data_model_store.c        通用持久化（双 bank、CRC、脏标记、延迟保存）
modbus_data_model_store_flash.c  Flash area 后端
modbus_data_model_shell.c        modbus_data shell
```

### 8.3 标志与类型

```c
MODBUS_REG_F_READABLE / WRITABLE / PERSISTENT
MODBUS_REG_ACCESS_RO / WO / RW / RW_PERSISTENT
struct modbus_data_model_coil/input/holding { name, addr, default_value, value, flags }
```

### 8.4 公共 API 要点

```c
modbus_data_model_register_table(&table);
modbus_data_model_init();
modbus_data_model_read/write_coil[_by_name](...);
modbus_data_model_read/write_holding[_by_name](...);
modbus_data_model_read/write_input[_by_name](...);
// 持久化
modbus_data_model_store_init(cfg);  modbus_data_model_store_save_now();
modbus_data_model_store_load();     modbus_data_model_store_clear();
modbus_data_model_foreach_persistent(...);
```

### 8.5 本工程状态

- 已启用核心数据模型；寄存器表在 `app/car_modbus/car_modbus_app.c`：线圈 0~39、输入 0~49、保持 0~49（与旧固件兼容的密集表），并注册静态信息（版本/编译时间等）。
- `CONFIG_MODBUS_DATA_MODEL_STORE` 未启用，即当前没有掉电持久化（与旧固件行为一致）；DTS 已预留 QSPI `modbus-store` 分区，需要时可开启。
- 消费者：car_supervisor（状态/电源线圈）、car_bms_mppt（BMS/MPPT 输入）、car_laser（距离/在线）、car_rtc、car_modbus_app。

---

## 9. modbus_tcp_server —— Modbus TCP 服务

### 9.1 定位

监听 Modbus TCP 端口（默认 502），完成 TCP MBAP/PDU ↔ Zephyr Modbus RAW ADU 的桥接，再把寄存器读写交给应用层 callback。模块不理解寄存器含义，不保存寄存器值。

### 9.2 目录结构

```text
modbus_tcp_server.c           TCP 服务线程/多客户端/超时/统计
modbus_tcp_server.h           对外结构、callback、查询接口
modbus_tcp_server_shell.c     modbus_tcp shell
```

### 9.3 公共 API 要点

```c
modbus_tcp_server_register_callbacks(&callbacks, user_data);
// callback: coil_read/write, input_read, holding_read/write
modbus_tcp_server_get_info/stats/clients/mem(...);
modbus_tcp_server_clear_stats();
```

### 9.4 常用 Kconfig

```conf
CONFIG_MODBUS_TCP_SERVER=y
CONFIG_MODBUS_TCP_MAX_CLIENTS=4
CONFIG_MODBUS_TCP_SERVER_PORT=502
CONFIG_MODBUS_TCP_SERVER_RAW_IFACE_NAME="RAW_0"
CONFIG_MODBUS_TCP_SERVER_STATS=y
CONFIG_MODBUS_TCP_SERVER_SHELL=y
```

依赖 Zephyr `MODBUS + RAW_ADU + NET_SOCKETS + POSIX_API`。

### 9.5 Shell

`modbus_tcp status / conn / stats / mem / clear`。

### 9.6 本工程状态

- 已启用（502 端口、最多 4 客户端、统计与 shell）。
- 应用层桥接在 `app/car_modbus/car_modbus_app.c`：TCP callback → `modbus_data_model`，即“上位机通过 TCP 读写寄存器表”。
- 与 `modbus_rtu_master`（uart7 BMS/MPPT 主机）共用同一套数据模型但互不冲突。

---

## 10. 子模块与工程内关键文件的关系速查

| 需要做的事 | 涉及模块 | 本工程落点 |
| --- | --- | --- |
| 读/写 Modbus 寄存器 | modbus_data_model | app/car_*/、src/system_def.h 的寄存器宏 |
| 提供 Modbus TCP 服务 | modbus_tcp_server + modbus_data_model | app/car_modbus/car_modbus_app.c |
| 网络是否就绪/事件 | network_manager_service | component/offline_log_service |
| 可信时间 | time_manager_service | component/offline_log_service、RTC/NTP 配置 |
| 复位原因/故障记录 | fault_dump_service | component/offline_log_service 启动事件 |
| 设备唯一身份 | device_identity_service | 离线日志文件头/事件 |
| OTA 镜像状态管理 | ota_manager_service + app/ota_http + app/car_ota_mqtt | MQTT + HTTP 远程 OTA、shell 运维命令 |
| 系统健康监督 | system_health_service | 预留（当前关闭） |
| 参数持久化 | device_param_server | 预留（当前关闭，DTS 分区已备） |

## 11. 备注

- 除 system_health_service 外，各子模块均带 `VERSION`（当前 1.0.0）；它们都是 git submodule，升级时需在各自仓库提交后再更新本工程 submodule 指针。
- 本工程没有统一收集 `module/*/*.conf`，所有子模块相关 Zephyr 配置显式写在 `prj.conf`，方便审计。
- 若新增子模块复用方，请先看其 README“接入方式”，按 `add_subdirectory + target_link_libraries` 接入，并保持“产品表/产品事件”在 app 层的边界约定。
