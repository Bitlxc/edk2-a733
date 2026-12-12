# Orange Pi 4 Pro Windows ARM64 移植

本项目面向搭载 Allwinner A733 的 **Orange Pi 4 Pro（香橙派 4 Pro）**，在上游 EDK2 固件基础上推进 Windows ARM64 启动和板载设备驱动。当前优先开发板载 **AIC8800D80 Wi-Fi**，GPU 驱动暂停。

> **开发版本，不可直接刷机。** 当前分支不是可安装的 Windows 镜像，也没有可用于日常联网的 Wi-Fi 驱动。不要用上游 SPI 镜像替换已有的 Windows 测试镜像或 Linux 回退路径。

## 当前进度

| 模块 | 状态 |
| --- | --- |
| Windows ACPI | 已迁入六张 ACPI 表的生成与发布代码，表生成和离线资源回归通过。默认关闭，构建时可用 `A733_WINDOWS_ACPI=TRUE` 启用。合并后的完整固件尚未完成构建和板端启动验证。 |
| 板载 Wi-Fi | 已迁入 SDPORT 主控和 WLAN 功能驱动原型。主控模拟测试、ARM64 验证包的编译和 Inf2Cat 检查通过。SDC1 实验节点仍禁用；Windows 尚未在板上完成 SDIO 枚举或联网验证。 |
| 启动与 USB | 旧版 Windows 启动、USB 接管和 U-Boot 回退流程见旧仓库，还没有在当前上游基线上重新验证。 |

## 开发入口

- [Windows ARM64 构建与离线验证](docs/windows-arm64.md)：EDK2 工作区、ACPI 生成、固件构建与验证边界。
- [板载 Wi-Fi 开发说明](drivers/wifi/aic8800/README.md)：驱动源码、诊断探针与历史进度。
- [Wi-Fi 后续开发计划](drivers/wifi/aic8800/DEVELOPMENT.md)：平台资源接管、SDIO 枚举及驱动验收条件。

## 上游与历史

本仓库是 [by-ai-for-ai/edk2-a733](https://github.com/by-ai-for-ai/edk2-a733) 的 Fork。Windows 移植在默认分支 `windows-arm64` 开发；`main` 保留上游基线。上游 README 中的 Linux、SPI 启动和发行版结果不代表本分支已通过 Windows 验证。

早期 Windows 启动实验和回退流程保留在 [Bitlxc/win11-arm64-orangepi4pro](https://github.com/Bitlxc/win11-arm64-orangepi4pro)。感谢上游 EDK2 移植及 TianoCore 的贡献者。许可与署名见 [LICENSE](LICENSE) 和 [LICENSING.md](LICENSING.md)。
