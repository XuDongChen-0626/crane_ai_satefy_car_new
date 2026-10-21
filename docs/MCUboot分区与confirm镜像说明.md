# MCUboot 分区与 confirmed 镜像说明（swap using move）

> 2026-10-20。记录"主槽/次槽大小不一致时，Zephyr 自带的 `signed.confirmed.hex` 不能直接烧 slot0"的问题、原理与处理方式。

## 1. 分区布局（V3 主板）

| 分区 | 起始 | 大小 |
|---|---|---|
| `boot_partition`（mcuboot） | 0x000000 | 128 KB |
| `slot0_partition`（image-0） | 0x020000 | **896 KB（0xE0000）** |
| `slot1_partition`（image-1） | 0x100000 | **768 KB（0xC0000）** |
| `coredump_partition` | 0x1C0000 | 128 KB |
| `app_storage_partition` | 0x1E0000 | 128 KB |

主槽比次槽大 **1 个扇区（128 KB）**，这是 MCUboot `swap using move` 的推荐布局：
move 算法需要把主槽镜像整体上移一个扇区来腾出交换空间。

## 2. 问题

Zephyr 的 `zephyr/cmake/mcuboot.cmake` 在 swap 模式下固定用 **slot1 的大小** 作为
`imgtool sign --slot-size`：

```cmake
dt_prop(slot_size PATH "${slot1_flash}" PROPERTY "reg" INDEX 1 REQUIRED)
...
imgtool sign ... --slot-size ${slot_size} --pad --confirm zephyr.hex zephyr.signed.confirmed.hex
```

因此 `zephyr.signed.confirmed.hex` 被补齐到 **768 KB**，confirm 标志（magic / image_ok /
copy_done）落在 `0x08020000 + 0xC0000` 附近。

而 MCUboot 读取**主槽** trailer 用的是槽自身的 `flash_area_get_size()`（`bootutil_misc.c`
的 `boot_swap_size_off()`），即 `0x08020000 + 0xE0000` 附近。

两者相差 128 KB → 把 `signed.confirmed.hex` 直接烧进 slot0 时，MCUboot 在 slot0 末尾
找不到 image_ok，镜像不会处于"已确认"状态。

实测（修复前）`zephyr.signed.confirmed.hex` 的地址范围：

```text
Min  0x08020000
Max  0x080DFFFF   <- 只到 768 KB（slot1 大小），slot0 末尾是 0x080FFFFF
Size 0xC0000
```

## 3. 处理方式

保留"主槽大一个扇区"的 move 优化布局，额外生成 **slot0 专用 confirmed 镜像**
（`CMakeLists.txt` 中的 post-build 步骤）：

| 产物 | 用途 | `--slot-size` |
|---|---|---|
| `zephyr.signed.bin` | **OTA 上传**（写入 slot1） | slot1：0xC0000 |
| `zephyr.signed.confirmed.hex` | 等大槽布局/参考用 | slot1：0xC0000 |
| **`zephyr.signed.confirmed.slot0.hex`** | **SWD / 产线烧写 slot0** | slot0：0xE0000 |

`project_config_flat_top.json` / `project_config_luffing.json` 的 `Flash.AppConfirmedHexPath`
已指向 `zephyr.signed.confirmed.slot0.hex`，`flash.ps1` 会直接烧它；OTA 仍用 `zephyr.signed.bin`。

> 主次槽不等大时，不要再用 `zephyr.signed.confirmed.hex` 直接烧 slot0。

## 4. 替代方案：把两个槽改成一样大

把 slot0 缩小到 0xC0000（768 KB，与 slot1 相同）后，Zephyr 自带的
`signed.confirmed.hex` 就是正确的，不需要额外步骤；代价是 move 模式下主槽可容纳的镜像上限
从约 768 KB 降到约 640 KB（`(N-1) × 扇区大小 - trailer`），并会多出 128 KB 未使用空间。

当前工程选择保留 896/768 KB 的不等大布局 + slot0 专用镜像。

## 5. 验证方法

- `zephyr.signed.confirmed.slot0.hex` 的地址范围应覆盖 **896 KB（0xE0000）**，最大地址应为
  **0x080FFFFF**（slot0 末尾）。
- 用 `imgtool verify -k keys/<variant>-rsa-2048.pem <zephyr.signed.confirmed.slot0.hex>` 校验签名，
  用另一版本的密钥应当失败。
- `flash -dry-run -include_bootloader` 应打印 `.../zephyr.signed.confirmed.slot0.hex`。

## 6. 相关代码

- Zephyr：`zephyr/cmake/mcuboot.cmake`（slot1 尺寸：89-107 行；signed/confirmed hex：226-256 行）
- MCUboot：`boot/bootutil/src/bootutil_misc.c`（`boot_swap_size_off()` 用槽自身大小）
- MCUboot 设计说明：`docs/design.md` 的 "Swap using move" 一节
- 同样适用于 `ai_safety_extened_module` 等"move 模式 + 主次槽不等大"的工程：
  要么给 slot0 单独签一份镜像，要么把两个槽改成一样大。
