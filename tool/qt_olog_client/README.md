# Craner 离线日志工具（Qt 上位机）

一个基于 Qt Widgets 的 PC 端工具，用于：

- 通过 **Telnet** 连接小车的 Zephyr shell，执行 `olog list / olog status /
  olog cleanup` 等命令；
- 把 `olog list` 的结果解析成树形文件列表（按日期目录/pending 分组）；
- 勾选单个/全部文件，调用本机安装的 **mcumgr**（UDP）逐个下载到本地；
- 下载前自动执行 `olog sync` 排空设备写入队列；文件之间默认等待 3 秒，
  失败重试基数默认 2 秒（按 1x/2x 退避，最多 3 次），均可在界面调整，
  避免短时间持续读写设备 SD/FAT 影响设备端运行；
- 失败重试前会删除本地半截文件；“停止下载”会取消剩余队列；
- 双击文件可直接下载该文件；下载队列支持“停止下载”；
- 勾选多个文件后可“删除选中文件”，命令自动排队逐条执行；
- 删除/清理命令完成后自动刷新文件列表；
- 内置终端输入框，可发送任意 shell/olog 命令（例如 `olog cleanup 2026-09-09`）；
- 右键单个文件可“删除该文件 (olog rm)”（需要固件配套的 `olog rm` 命令）；
- 右键日期目录可直接执行该日期的 `olog cleanup` 删除整目录；
- 下载使用外部 `mcumgr` 命令行工具（与手敲 `mcumgr fs download` 等价），
  不重复实现 SMP/CBOR 协议。
- 自动记住设备 IP、端口、mcumgr 路径、保存目录与窗口位置（QSettings）。
- 菜单栏“工具 → 离线日志解析浏览器...”：把本地下载目录里所有离线日志解析为
  有信任时间 / pending → 日期 → 内容类型 → 按时间排列的记录浏览。
- 菜单栏“工具 → OTA 固件管理...”：通过 MCUmgr UDP 上传固件并执行 image list/test/reset，
  也提供固件列表、image confirm 和单步复位。另一个 OTA 步骤正在执行时，设备会立即返回 busy。

## 依赖

- Qt 6（Qt 5.15 也可）Widgets + Network 模块
- CMake >= 3.16、支持 C++17 的编译器（MSVC 已自动加 `/utf-8`）
- 设备侧：
  - Telnet shell（Zephyr，端口默认 23）
  - `mcumgr` 服务（UDP 端口默认 1337），并启用 MCUmgr IMG、OS 与 FS 组
- PC 侧：
  - [mcumgr](https://github.com/apache/mynewt-mcumgr) 命令行，能执行
    `mcumgr --conntype udp --connstring <ip>:1337 fs download ...`

## 构建

```bash
cd tool/qt_olog_client
cmake -B build -DCMAKE_PREFIX_PATH=<Qt 安装目录>
cmake --build build
```

Windows 示例（Qt6 + MSVC）：

```powershell
cmake -B build -DCMAKE_PREFIX_PATH="C:\Qt\6.7.0\msvc2022_64"
cmake --build build --config Release
```

运行 `build/craner_olog_client`（或 Release 目录下对应 exe）。

## 使用流程

1. 填写设备 IP（如 `192.168.61.36`）与 Telnet 端口（23），点“连接”。
2. 点“刷新文件列表 (olog list)”，等待命令输出完成后，树中会按目录显示文件与大小。
3. 可选操作：
   - “查看状态 (olog status)”查看 SD/队列/信任状态；
   - “清理日期”输入 `YYYY-MM-DD` 后点“执行清理”，删除该日期目录；
     留空则执行自动清理策略（保留 30 天 + 容量保护）；
   - 下方“自定义命令”可发送任意 olog/shell 命令，例如 `olog status`；
   - 右键文件可“复制远程路径”；右键日期目录可“删除该日期目录”。
4. 下载：
   - 设置 mcumgr 可执行文件路径（默认使用 PATH 里的 `mcumgr`）与 UDP 端口（1337）；
   - 选择本地保存目录；
   - 勾选文件后点“下载选中文件”，或直接“下载全部文件”；
   - 本地目录按远端结构保存，例如
     `/SD:/olog/2026-09-09/car_luffing_2026-09-09_...log`
     保存为 `<保存目录>/olog/2026-09-09/car_luffing_...log`。
     （平头车型为 `car_flat_...`；pending 文件为 `<车型>_pending_boot_*.log`）

## 说明与限制

- 文件列表来自 `olog list` 的输出解析；若输出被截断（Telnet 超时），树会只显示
  已收到的部分，可再次刷新。
- 下载是逐文件串行调用 mcumgr；大文件/全部下载期间界面仍可操作，但请不要同时
  启动两批下载。
- 单文件删除使用固件新增的 `olog rm <path>`（路径必须是 `/SD:/olog/*` 下的日志
  文件，且不允许删除当前正在写入或正在被下载的文件）；也可在“自定义命令”里手动
  发送 `olog rm /SD:/olog/2026-09-09/xxx.log`。
- 下载的是“当前正在写入的文件”时，固件应用层会先把该文件关闭再供下载，完成后
  重新打开继续追加（见固件 offline_log_service 的 hold/release 逻辑），因此下载
  内容是稳定快照。

## 目录结构

```text
tool/qt_olog_client/
├── CMakeLists.txt
├── README.md
└── src/
    ├── main.cpp
    ├── mainwindow.{h,cpp}       # 界面与业务逻辑
    ├── telnet_client.{h,cpp}    # 极简 Telnet / shell 命令封装
    └── mcumgr_downloader.{h,cpp}# 串行调用 mcumgr CLI
```
