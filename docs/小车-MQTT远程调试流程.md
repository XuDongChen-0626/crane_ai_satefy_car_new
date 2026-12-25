# 小车 MQTT 远程调试流程

## 1. 方案概述

远程调试复用小车当前已经建立的 MQTT 连接和 Broker，不增加服务器、公网监听端口或第二条 MQTT 连接。

消息按顶层 `type` 分成两类：

- `type=session`：登录、注销、会话过期等会话管理；
- `type=debug`：会话建立后的持续 Shell 终端流。

专用 Zephyr Shell 传输后端和日志后端在开机时处于静默状态：

- 不读取输入；
- Shell 输出全部丢弃，不发布 MQTT；
- 不启用 Shell 日志转发；
- 只有远程调试会话登录成功后才使能输入输出。

登录成功后，传输后端和 Shell 日志后端持续工作。Shell 同步输出、`net ping` 等异步任务输出、系统日志和 Ctrl-C 交互都通过同一终端流传输，不再等待某条命令处理函数返回。此时可使用 `log status`、`log enable`、`log disable`、`log halt` 和 `log go` 查询或控制日志。

每个 Shell 后端独立维护自己的日志过滤器和队列。在 MQTT 调试终端执行 `log enable` 或 `log disable` 只影响 `shell_debug_backend`，不会修改 Telnet 的 `shell_telnet_backend` 或串口的 `shell_uart_backend`。登录和注销只激活或停用 MQTT 日志后端，不重写模块过滤策略；当前运行期间设置的级别会在后续调试会话中保留。

MQTT 日志队列为 512 字节，队列满时使用非阻塞策略：只丢弃 MQTT 后端的溢出日志，不阻塞系统日志线程，也不影响 Telnet 和串口输出。

## 2. MQTT Topic 与账号

### 2.1 Topic

```text
云端 → 小车：
ai_safety/<device-tag>/car/debug/server/car

小车 → 云端：
ai_safety/<device-tag>/car/debug/car/server
```

`<device-tag>` 由 `device.no` 生成。例如 `device.no=001` 时：

```text
订阅命令 Topic：ai_safety/ais001/car/debug/server/car
接收输出 Topic：ai_safety/ais001/car/debug/car/server
```

### 2.2 账号与密码

调试账号：

```text
ai_safety_car_<device-tag>
```

例如 `device.no=001` 时为 `ai_safety_car_ais001`。

默认密码为 `emb123456`，由 `CONFIG_APP_DEBUG_MQTT_PASSWORD` 提供。密码不会写入日志或响应。

### 2.3 安全边界

当前复用明文 MQTT（默认 1883），尚未启用 TLS。调试密码、会话 ID、命令和输出没有端到端加密，只适合内部验证或受控网络。

上线前至少在 Broker 上配置精确 Topic ACL，禁止调试命令使用 retained 消息。

## 3. 会话协议：`type=session`

### 3.1 登录

```json
{
  "type": "session",
  "event": "login",
  "reqId": "pc-login-001",
  "username": "ai_safety_car_ais001",
  "password": "emb123456",
  "ttlSeconds": 1800
}
```

`reqId` 必填；`ttlSeconds` 可选，默认 1800 秒，设备限制在 60～3600 秒。

成功应答：

```json
{
  "type": "session",
  "event": "login",
  "reqId": "pc-login-001",
  "result": "ok",
  "sessionId": "0123456789abcdef0123456789abcdef",
  "ttlSeconds": 1800
}
```

设备先发布 `login_ok`，成功后才开启 Shell 输入输出传输。登录失败时 `result=fail`，并带 `error`、`message`。连续 5 次密码错误后锁定 60 秒。

新登录请求使用不同 `reqId` 时，设备会关闭旧会话、发送 Ctrl-C 并等待 Shell 空闲后建立新会话。

### 3.2 注销

```json
{
  "type": "session",
  "event": "logout",
  "reqId": "pc-logout-001",
  "sessionId": "0123456789abcdef0123456789abcdef"
}
```

设备立即关闭调试传输、清空待发送输出，并向 Shell 发送 Ctrl-C 清理当前输入或异步命令。清理完成后发布：

```json
{
  "type": "session",
  "event": "logout",
  "reqId": "pc-logout-001",
  "sessionId": "0123456789abcdef0123456789abcdef",
  "result": "ok",
  "error": "",
  "message": "logged out"
}
```

### 3.3 会话过期

```json
{
  "type": "session",
  "event": "expired",
  "reqId": "",
  "sessionId": "0123456789abcdef0123456789abcdef",
  "result": "expired",
  "error": "session_expired",
  "message": "debug session expired"
}
```

主动注销、超时、MQTT 断线或设备重启都会销毁会话。

## 4. 持续终端协议：`type=debug`

### 4.1 输入命令

```json
{
  "type": "debug",
  "reqId": "pc-input-001",
  "sessionId": "0123456789abcdef0123456789abcdef",
  "cmd": "net ping 8.8.8.8"
}
```

`cmd` 是实际 Shell 命令。设备在末尾附加 `\r\n` 后写入 Shell 输入流，并立即确认接收：

```json
{
  "type": "debug",
  "reqId": "pc-input-001",
  "sessionId": "0123456789abcdef0123456789abcdef",
  "result": "accepted",
  "error": "",
  "message": ""
}
```

`accepted` 只表示字节已进入 Shell 输入缓冲，不表示命令执行完成。用户可以在终端中继续输入下一条命令。

未登录时收到的 `debug` 消息会被静默忽略，不产生 MQTT 应答。

### 4.2 持续输出流

会话使能后，Shell 的全部输出都会作为终端流持续发布：

```json
{
  "type": "debug",
  "sessionId": "0123456789abcdef0123456789abcdef",
  "chunk": 17,
  "data": "28 bytes from 8.8.8.8 to 192.168.61.36: icmp_seq=2 ttl=105 time=246 ms\r\n"
}
```

- `data` 是 Shell 原始输出字节，最多 192 字节一个分片；
- `chunk` 是会话级递增序号，从 1 开始，整个会话内持续递增；
- 新命令不会重置 `chunk`；
- 输出可能来自普通同步命令，也可能来自 `net ping` 等异步任务；
- 终端流没有通用的 `last` 或 `returnCode`，因为异步输出可能持续到命令返回之后；
- 客户端按 `chunk` 去重和排序，直接追加到终端显示即可。

### 4.3 Ctrl-C / 停止当前命令

```json
{
  "type": "debug",
  "reqId": "pc-ctrl-c-001",
  "sessionId": "0123456789abcdef0123456789abcdef",
  "control": "ctrl_c"
}
```

设备向 Shell 输入流写入 `0x03`。如果 `net ping` 正在执行，Zephyr 的 Shell bypass 回调会收到 Ctrl-C 并停止 ping；普通命令行编辑状态也会被清除。

成功后返回与命令输入相同的 `result=accepted` 确认。

### 4.4 输入错误

会话有效时，以下情况返回 `type=debug`、`result=fail`：

- `sessionId` 不匹配：`unauthorized`；
- Shell 输入缓冲已满：`queue_full`；
- `cmd` 为空或超过 Shell 命令行长度：`invalid_command`；
- 既没有 `cmd` 也没有 `control=ctrl_c`：`missing_cmd`。

## 5. 会话静默与异步命令清理

设备开机时：

```text
debug_lifecycle = DISABLED
debug_transport_enabled = 0
```

Shell 的任何输出都在 transport write 处直接丢弃，不进入 MQTT。

登出、会话过期或 MQTT 断线时，立即停止输出并关闭 Shell 日志后端，再清空调试输出队列，因此会话结束后不会继续发布系统日志。

会话关闭时：

1. 立即将 `debug_transport_enabled` 设为 0，停止 MQTT 调试输出；
2. 关闭 Shell 日志后端；
3. 清空待发送输出缓冲；
4. 向 Shell 写入 Ctrl-C；
5. 等待 Shell bypass 结束、命令执行结束且输入缓冲为空；
6. 稳定 50 ms 后恢复到 `DISABLED`；
7. 如果存在重新登录请求，再建立新会话并发布 `login_ok`。

这样可以避免上一个会话中仍在运行的异步命令输出泄漏到新会话。

## 6. Qt 上位机

已提供 `tool/qt_remote_debug_client`：

- 自动订阅、登录和生成 `reqId`；
- 登录后输入框持续可用，不需要等待命令执行完成；
- 设备关闭 Shell echo，Qt 在发送命令时本地渲染 `car-debug> <命令>`，用于区分每次命令和输出；
- 自动按会话级 `chunk` 拼接终端输出；
- 提供“停止 (Ctrl-C)”按钮；
- 支持 ↑/↓ 命令历史。

使用和构建说明见 `tool/qt_remote_debug_client/README.md`。

## 7. 关键配置

```conf
CONFIG_APP_DEBUG_MQTT=y
CONFIG_APP_DEBUG_MQTT_COMMAND_TOPIC="ai_safety/%s/car/debug/server/car"
CONFIG_APP_DEBUG_MQTT_REPLY_TOPIC="ai_safety/%s/car/debug/car/server"
CONFIG_APP_DEBUG_MQTT_USERNAME_PREFIX="ai_safety_car_"
CONFIG_APP_DEBUG_MQTT_PASSWORD="emb123456"
CONFIG_APP_DEBUG_MQTT_SESSION_DEFAULT_TTL_S=1800
CONFIG_APP_DEBUG_MQTT_SESSION_MIN_TTL_S=60
CONFIG_APP_DEBUG_MQTT_SESSION_MAX_TTL_S=3600
CONFIG_APP_DEBUG_MQTT_MAX_FAILED_LOGINS=5
CONFIG_APP_DEBUG_MQTT_LOCKOUT_TIME_S=60
CONFIG_APP_DEBUG_MQTT_CHUNK_SIZE=192
CONFIG_APP_DEBUG_MQTT_RX_BUFFER_SIZE=512
CONFIG_APP_DEBUG_MQTT_TX_BUFFER_SIZE=2048
CONFIG_APP_DEBUG_MQTT_LOG_QUEUE_SIZE=512
CONFIG_APP_DEBUG_MQTT_PROMPT=""
```

## 8. 设计与限制

- 远程调试与 OTA 共用现有 MQTT 连接和 `car_uplink` 联网控制，不新增 MQTT 客户端。
- 未登录时保持静默，不发布调试输出。
- 使用独立 Zephyr Shell 实例，不启用 Zephyr 原生 MQTT Shell 后端。
- 新注册的 Shell 命令和异步 workqueue 输出自动进入终端流。
- 输出缓冲满时会阻塞 Shell 输出等待 MQTT 排空，以保持终端字节不丢失。
- 当前尚未启用 TLS/mTLS，不能将明文 MQTT 调试通道直接暴露在不可信公网账号下。
