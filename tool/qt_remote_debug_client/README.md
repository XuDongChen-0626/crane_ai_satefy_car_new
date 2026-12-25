# Craner 小车 MQTT 远程调试上位机

基于 Qt Widgets + Qt Network 的桌面终端，用来连接小车现有的 MQTT 远程调试接口。
程序内置一个轻量的 MQTT 3.1.1 客户端，不依赖额外的 Qt MQTT 模块或第三方
MQTT 动态库。

## 使用方式

1. 构建并运行 `craner_remote_debug_client.exe`。
2. 填写 MQTT Broker、端口、MQTT 用户和密码。
3. 填写设备编号，例如 `001`。程序自动生成：
   - 调试账号：`ai_safety_car_ais001`
   - 设备标签：`ais001`
   - 下行调试 Topic：`ai_safety/ais001/car/debug/server/car`
   - 上行终端 Topic：`ai_safety/ais001/car/debug/car/server`
4. 填写设备调试密码（默认 `emb123456`）和会话有效期。
5. 点击“连接并登录”。连接、订阅、会话登录全部自动完成。
6. 在底部输入框中输入普通 Shell 命令并按 Enter，终端会实时显示设备输出。
   输入框支持 ↑/↓ 浏览历史命令，并可在异步命令运行期间继续使用“停止 (Ctrl-C)”按钮。

上位机会为每次登录和输入自动生成 `reqId`，自动附加 `sessionId`，发送
`type=session` 或 `type=debug` 消息；命令直接放在 `cmd` 字段。登录后设备以
持续终端流返回会话级 `chunk` 分片，可覆盖 `net ping` 等异步命令输出。

## 界面说明

- 登录后终端传输持续工作，不需要等待上一条命令完成才能输入下一条命令。
- 发送命令时由上位机在输出区渲染 `car-debug> <命令>`，方便区分每次命令及其输出；设备端关闭 Shell echo，避免重复回显。
- 输出按会话级 `chunk` 去重和拼接，异步输出会自动显示。
- “停止 (Ctrl-C)”发送 `control=ctrl_c`，可终止 `net ping` 等异步命令。
- 设备未建立调试会话时保持静默；会话过期或断开后会清除本地 `sessionId`。
- “清屏”只清除本地上位机显示的终端内容，不影响设备状态。

## 构建

Qt 6（Qt 5.15 也可），需要 Widgets 和 Network 模块：

```powershell
$qt = "D:\Software\QT_Creator\6.11.2\mingw_64"
$mingw = "D:\Software\QT_Creator\Tools\mingw1310_64\bin"
$env:PATH = "$mingw;$qt\bin;$env:PATH"
cmake -S . -B build -G Ninja `
  -DCMAKE_PREFIX_PATH="$qt" `
  -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_CXX_COMPILER="$mingw/g++.exe"
cmake --build build
```

生成独立发布目录：

```powershell
$deploy = "release\craner_remote_debug_client_v0.3_win64"
New-Item -ItemType Directory -Force $deploy | Out-Null
Copy-Item build\craner_remote_debug_client.exe $deploy
& "$qt\bin\windeployqt.exe" --release "$deploy\craner_remote_debug_client.exe"
```

## 安全说明

当前版本与固件第一阶段一致，使用明文 MQTT（默认端口 1883）。Broker 密码和
调试密码不会写入 QSettings，但会在网络传输中出现。上线前应配置精确 Topic ACL，
后续再升级 TLS/mTLS。
