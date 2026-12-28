# 小车 MQTT + HTTP 远程 OTA 流程

## 1. 方案概述

小车通过工控机的网络共享主动向外连接 MQTT Broker 和 HTTP 文件服务器，
由云端通过 MQTT 下发 OTA 命令，固件通过 HTTP 下载到 MCUboot `slot1`，
验证并确认后完成升级。小车不需要监听公网端口，也不需要配置入站端口映射。

升级流程与附属模块保持一致：

```text
ota_download -> ota_test -> reset -> ota_boot -> ota_confirm
```

HTTP 下载完成后只暂存镜像，不会自动切换或重启。

## 2. MQTT 配置

### 2.1 话题

话题中的 `%s` 由设备参数 `device.no` 格式化生成，例如 `device.no=001`
时设备标签为 `ais001`。

```text
云端 -> 小车：
ai_safety/%s/car/ota/server/car

小车 -> 云端：
ai_safety/%s/car/ota/car/server
```

示例：

```text
ai_safety/ais001/car/ota/server/car
ai_safety/ais001/car/ota/car/server
```

订阅命令使用 MQTT QoS 1，OTA 应答也使用 QoS 1。

### 2.2 MQTT Client ID

Client ID 格式：

```text
ais<device.no>-car-<hardware-short-id>
```

例如：

```text
ais001-car-1a2b
```

`hardware-short-id` 由设备身份服务从硬件信息生成，用于避免两个误配置为
相同 `device.no` 的设备互相顶掉 MQTT 会话。

### 2.3 参数

设备参数保存在 QSPI `param-store` 分区，可通过串口 Shell 修改：

```text
param set device.no 001
param set mqtt.svr mqtt.craner.hk
param set mqtt.port 1883
param set mqtt.user hkcrctest
param set mqtt.psw <password>
param save
```

`param save` 后 MQTT 任务会自动使用新参数重新连接。密码不会写入日志。

默认 Broker 为：

```text
mqtt.craner.hk:1883
```

如果现场需要修改 Broker 或账号，建议使用参数命令，不要为每台设备重新编译。

## 3. OTA 命令

### 3.1 下载固件

```json
{
  "cmd": "ota_download",
  "requestId": "675000000000000000000002",
  "url": "http://example.com/firmware/zephyr.signed.bin"
}
```

设备先返回 `result=accepted`，随后在后台下载。下载完成后异步发送
`result=ok` 或 `result=fail`。

成功应答包含：

```text
slot, body_size, image_size, version, hash
```

`hash` 是镜像 SHA-256 的前 8 位十六进制字符。

### 3.2 设置测试启动

```json
{
  "cmd": "ota_test",
  "requestId": "675000000000000000000003",
  "hash": "a1b2c3d4"
}
```

`ota_test` 只设置 MCUboot 测试启动标志，不会立即重启。`hash` 必须与
`ota_download` 成功应答一致，且必须精确为 8 位十六进制字符。

### 3.3 重启

```json
{
  "cmd": "reset",
  "requestId": "675000000000000000000004"
}
```

设备先发布成功应答，等待 2 秒后执行冷复位。

### 3.4 查询镜像

```json
{
  "cmd": "ota_info",
  "requestId": "675000000000000000000005"
}
```

返回内容包括当前确认状态、MCUboot swap 类型，以及 `slot0`/`slot1`
镜像的槽位、版本、hash、大小和状态标志。

### 3.5 确认新固件

新固件启动并连接 MQTT 后，如果镜像尚未确认，会主动发布一条
`cmd=ota_boot`、`result=testing` 的状态消息。

业务验证通过后发送：

```json
{
  "cmd": "ota_confirm",
  "requestId": "675000000000000000000006"
}
```

也可以携带当前镜像的 8 位 hash。若超过
`CONFIG_OTA_MANAGER_SERVICE_TEST_TIMEOUT_S`（当前 3600 秒）仍未确认，
设备将重启回滚到旧镜像。

## 4. HTTP 下载要求

- 上传 `zephyr.signed.bin`，不要上传未签名固件。
- 使用当前车型签名密钥构建的固件。
- HTTP 地址必须为明文 `http://`，且仅支持 IPv4 地址或可解析的 IPv4
  DNS 域名。
- 服务器必须返回 `200` 和大于 0 的 `Content-Length`。
- 不支持 HTTPS、重定向、chunked 传输和压缩响应。
- URL 最大长度 255 字节。
- 镜像大小必须不超过 `slot1` 的 768 KiB。

## 5. OTA 期间的系统行为

HTTP 下载写入 `slot1` 期间：

- 暂停全部业务健康事件判断，避免网络下载和 Flash 擦写造成离线误判。
- 暂停 CCTV/网桥 ICMP 探测。
- 暂停 RTC 自动软休眠和 STM32 硬待机调度。
- 看门狗继续正常喂狗。

下载成功或失败后立即恢复正常健康监测和电源调度。

### 联网通道状态与 MQTT 重连

小车通过工控机 share 访问外部网络，外部 MQTT 连接受独立 uplink 状态门控：

```text
local_down -> host_down -> host_stabilizing -> host_up
```

- 本地 Ethernet carrier 或 IPv4 未就绪时，不发送工控机 ICMP，也不进行
  DNS、TCP 或 MQTT 重连。
- 本地正常后，使用独立 ICMP context 探测默认 IPv4 网关（当前
  `192.168.61.2`）。连续失败达到阈值后停止 MQTT 重连；已经建立的远程
  HTTP 连接由 Socket 错误自行结束，同时后台只低频探测工控机网关。
- 网关恢复需要连续成功并经过稳定期后，才允许 MQTT 重新连接。
- MQTT 连接成功并收到 CONNACK、SUBACK 后才视为订阅完成。
- PINGREQ 发出后若未在规定时间内收到 PINGRESP，主动终止本地连接。
- 工控机网关正常但 DNS、TCP、CONNACK、SUBACK 或 PINGRESP 失败时，MQTT
  按 5 秒、10 秒、20 秒……逐步增加到 5 分钟指数退避。

工控机探测使用自己的 ICMP context、信号量、sequence 和网关目标地址；
CCTV（`192.168.61.52`）和网桥（`192.168.61.62`）仍由 `car_supervisor`
使用独立 context 探测，互不共享回复信号量。

## 6. 平头与动臂固件

平头和动臂使用不同的 MCUboot 签名密钥：

```text
平头：keys/craner_car_flat_top-rsa-2048.pem
动臂：keys/craner_car_luffing-rsa-2048.pem
```

云端必须根据设备车型下发对应签名镜像。如果下发错误车型的固件，MCUboot
会拒绝交换镜像，设备继续运行旧固件。

构建命令：

```powershell
.\dev.ps1 build -config project_config_flat_top.json -target all -pristine
.\dev.ps1 build -config project_config_luffing.json -target all -pristine
```

对应可上传文件：

```text
build/craner_car_stm32h743zit6_v3_flat_top/craner_ai_safety_car/zephyr/zephyr.signed.bin
build/craner_car_stm32h743zit6_v3_luffing/craner_ai_safety_car/zephyr/zephyr.signed.bin
```

局域网 MCUmgr UDP OTA 已恢复：IMG 组用于固件上传、擦除、test/confirm，OS 组
用于局域网复位，FS 组继续用于拉取 SD 卡离线日志。远程 MQTT+HTTP OTA 和局域网
MCUmgr OTA 完全对等，通过应用层 `ota_arbiter` 的单一 OTA 步骤锁互斥：

- 每个 OTA 步骤执行前都以非阻塞方式尝试获取锁；获取失败立即返回 busy，不等待、不抢占。
- 远程 HTTP 下载进入队列前获取锁，并持有到整个下载、slot1 写入和校验结束。
- 远程下载成功入队后才返回 `accepted`，随后按既有格式返回最终 `ok/fail` 结果。
- `ota_test`、`reset`、`ota_confirm`、`ota_info` 保持原有同步应答流程；拿不到锁时直接返回 `fail` 和失败原因，不改变上位机协议。
- MCUmgr 多分片 `image upload` 在首个分片获取锁并持续持有到上传完成、出错或空闲超时；上传期间其他 OTA 步骤返回 `EBUSY`。
- MCUmgr 的 IMG 命令和 OS reset 在步骤执行期间持锁；远程正在执行 OTA 步骤时直接返回 `EBUSY`。
- FS 日志下载只访问 SD 卡，不获取 OTA 步骤锁，不受影响。

由于锁按步骤而不是按整条业务流程持有，两边步骤可能先后交替执行。各流程后续的
hash 校验会阻止错误镜像被 test 或 confirm，不会发生跨流程并发写坏 slot1。
## 7. 关键配置

默认已在 `prj.conf` 和两个产品配置中启用：

```text
CONFIG_APP_PARAMS=y
CONFIG_APP_CAR_UPLINK=y
CONFIG_APP_OTA_HTTP=y
CONFIG_APP_MQTT_OTA=y
CONFIG_APP_MQTT_OTA_COMMAND_TOPIC="ai_safety/%s/car/ota/server/car"
CONFIG_APP_MQTT_OTA_REPLY_TOPIC="ai_safety/%s/car/ota/car/server"
CONFIG_APP_MQTT_CID_SUFFIX="-car"
CONFIG_APP_MQTT_RECONNECT_MIN_DELAY_MS=5000
CONFIG_APP_MQTT_RECONNECT_MAX_DELAY_MS=300000
CONFIG_APP_MQTT_PING_TIMEOUT_MS=10000
CONFIG_OTA_ARBITER=y
CONFIG_OTA_ARBITER_UPLOAD_TIMEOUT_MS=30000
CONFIG_MCUMGR_GRP_IMG=y
CONFIG_MCUMGR_GRP_IMG_UPLOAD_CHECK_HOOK=y
CONFIG_MCUMGR_GRP_IMG_MUTEX=y
CONFIG_MCUMGR_GRP_OS=y

# 网络池与附属模块对齐
CONFIG_NET_PKT_RX_COUNT=48
CONFIG_NET_PKT_TX_COUNT=32
CONFIG_NET_BUF_RX_COUNT=48
CONFIG_NET_BUF_TX_COUNT=32
CONFIG_NET_MAX_CONTEXTS=12
CONFIG_NET_MAX_CONN=12
CONFIG_NET_SOCKETS_SERVICE_STACK_SIZE=4096
```
