# craner_ai_safety_car

塔吊 AI 安全小车（flat-top / luffing-jib）的 Zephyr 独立工程，
由 STM32CubeIDE/FreeRTOS/LwIP/Mongoose 固件
（`crane_ai_satefy_car`）重构而来，框架与
`craner_sensor_hub` 一致。

## 与旧工程的对应关系

| 旧工程（FreeRTOS + HAL + LwIP） | 本工程（Zephyr） |
| --- | --- |
| `crane_ai_satefy_car.ioc` / CubeMX 初始化 | `boards/craner/craner_car_stm32h743zit6_v3/`（设备树） |
| `Core/Src/main.c` + `freertos.c` | `src/main.c` + `src/car_task.c`（线程创建） |
| `cmsis_os.h` / FreeRTOS API | Zephyr kernel + `src/osal_zephyr.h` |
| HAL UART + DMA 串口管理 | `component/uart_manage/`（Zephyr 中断驱动版） |
| `Com/MODBUS-LIB` RTU 主机 | `component/am_modbus/`（Zephyr 移植版） |
| `Com/modbus_tcp_server/*` 手写寄存器库 | `module/modbus_data_model` + `module/modbus_tcp_server` |
| HAL RTC / PWR / BBRAM | Zephyr RTC/BBRAM + `src/pwr_stm32.c` |
| HAL GPIO | Zephyr GPIO + DTS alias |
| Mongoose Web OTA（端口 80，双 Bank） | **MCUboot + MQTT/HTTP 远程 OTA** |

## 串口分配（与原工程一致）

| 功能 | 串口 | 引脚 (TX/RX) | 波特率 |
| --- | --- | --- | --- |
| 调试/Shell/printf | uart5 | PB6/PB5 | 115200 |
| GPS（预留，当前未启用解析） | usart3 | PD8/PD9 | 115200 |
| 激光测距 1 | usart6 | PC6/PC7 | 115200 |
| 激光测距 2 | usart2 | PD5/PD6 | 115200 |
| BMS + MPPT Modbus RTU 主机 | uart7 | PE8/PE7 | 9600 |
| 预留 | uart8 | PE1/PE0 | 9600 |

## 编译 / 烧录 / OTA（标准流程）

首次拉取后初始化子模块：

```powershell
git submodule update --init --recursive
```

在工程根目录执行：

```powershell
.\dev.ps1 build -config project_config_flat_top.json -target all -pristine
.\dev.ps1 flash -config project_config_flat_top.json -include_bootloader
```

固件升级同时支持 MQTT + HTTP 远程 OTA 和局域网 MCUmgr UDP OTA，详见
`docs/小车-MQTT-HTTP-OTA流程.md`。两条链路完全对等，通过应用层 OTA 步骤互斥锁保证同一时间只有一方的某个 OTA 步骤可以读写 slot1。局域网环境下可直接通过 MCUmgr UDP 1337 上传固件、管理镜像或下载离线日志。

远程 Shell 调试复用现有 MQTT 连接，详见 `docs/小车-MQTT远程调试流程.md`。
第一阶段使用明文 MQTT 会话认证，上线前应配置精确 Topic ACL。
配套 Qt 终端位于 `tool/qt_remote_debug_client`；持续终端流发布版位于 `tool/qt_remote_debug_client/release/craner_remote_debug_client_v0.3_win64`。

## 寄存器语义

Modbus TCP 寄存器地址与旧固件保持一致（输入寄存器 0~49、保持寄存器 0~49、
线圈 0~39，功能码 01/03/04/05/06/15/16），由
`app/car_modbus/car_register_map.c` 以表驱动方式定义，业务代码通过
`modbus_data_model` API 读写。

## 已知差异与注意事项

- 时钟按本项目 H743 板级配置（HSE 25 MHz，PLL 240 MHz，
  LSE RTC）。旧 Cube 代码使用 HSI PLL 400 MHz；如目标 PCB 无 HSE 晶振，
  需改为 HSI 时钟树（修改板级 DTS 的 `&pll`/`&rcc`）。
- Modbus 寄存器当前不启用掉电持久化（`modbus_data_model` store 关闭），
  行为与原固件一致；需要持久化时打开 QSPI 分区配置即可。
- GPS 物理解析保持关闭（同旧固件），RTC 时间由上位机经保持寄存器 3 授时。
- 红色电源灯由硬件直接供电；蓝色心跳灯由 `system_health_service` 控制，
  正常为 1 秒亮 / 1 秒灭，离线事件按最高优先级短闪，旧的 `HeartLedTask`
  只在健康灯后端关闭的兼容构建中启用。看门狗由健康服务后端统一喂狗。

