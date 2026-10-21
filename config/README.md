# 产品配置说明

`config/` 存放不同整车版本/现场网络环境的 Kconfig 片段，由
`project_config_<variant>.json` 的 `Build.ExtraConf` / `Build.SysbuildConf` 引入。

本工程有两个版本，**没有默认 `project_config.json`，构建时必须显式指定**：

```text
project_config_flat_top.json  -> config/product_{ProductId}_flat_top.conf
                              -> config/product_{ProductId}_flat_top_sysbuild.conf
project_config_luffing.json   -> config/product_{ProductId}_luffing.conf
                              -> config/product_{ProductId}_luffing_sysbuild.conf
```

- 当前 `ProductId = 61`（192.168.61.x 网段）。
- 两个版本使用独立 OTA 签名密钥，`*_sysbuild.conf` 中的
  `SB_CONFIG_BOOT_SIGNATURE_KEY_FILE` 分别指向
  `keys/craner_car_flat_top-rsa-2048.pem` / `keys/craner_car_luffing-rsa-2048.pem`。
- 注意：Zephyr 在未显式指定 `BOOT_SIGNATURE_KEY_FILE` 时会回退到 MCUboot 仓库自带的**公开示例密钥**，
  因此本工程没有根目录 `sysbuild.conf`，所有构建都必须通过项目配置传入 SysbuildConf。
- 新增产品时复制一套 `product_<id>_*.conf` 与对应的 `project_config_<variant>.json`，
  路径里用 `{ProductId}` / `{BoardName}` 占位符保持通用。

详细说明（密钥生成、产线烧写、OTA、验签）见 `docs/双版本密钥与构建说明.md`。
