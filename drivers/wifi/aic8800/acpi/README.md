# SDC1 ACPI 资源离线草案

`Sdc1Lab.asl` 只用于桌面工具验证，不进 DSDT/FDF，不装入任何板端 ACPI 表。控制器和两个子设备均返回 `_STA = 0`；故意不填 `_HID`、`_CID` 或虚构的 GPIO/唤醒资源。验证脚本只在这个隔离草案中忽略 iASL 6141（没有 `_HID`/`_ADR` 的 host），这不是面向 Windows 的合规测试。

在 WSL 用 `bash drivers/wifi/aic8800/acpi/verify.sh`；需要 `iasl`、`acpiexec` 和 `python3`。输出到 `build/a733-sdio-acpi`。它实际加载并求值 AML，再按 ACPI 描述符布局核对 MMIO `0x04021000/0x1000`、电平高触发且独占的拟用 GSIV `194`、两个非可移除子设备的 `_ADR=1/2`，以及三个 `_STA=0`。

板端 Linux vendor 驱动按物理 `phy_index` 为 IRQ action 命名；不能拿那个 `mmcN` 跟 Linux MMC class `mmcN` 直接关联。实测 `/sys/.../4021000.sdmmc/mmc_host/mmc2` 对应 DT `<0 162 4>`；通过板载 `wlan0` 发包时，`wakeupgen 162`（IRQ action 名 `mmc1`）递增，`163` 不变。参考源的 wakeupgen 在运行态直接传给父 GIC、不重写 SPI 单元；按 `SPI + 32` 拟用 `194`。这还没有证实 Windows 收到该中断、可用唤醒或确定电源/时钟所有权，故只保留离线草案。

落地前需要：合法且唯一的 host `_HID`（不宣称 `PNP0D40`）、实机电源/引脚/时钟接管证据、可验证的 IRQ 与 wake 方案、两个 SDIO function 的 Windows 实测匹配，以及有需要时为实际 GPIO 资源提供控制器。草案未放入默认构建或安装路径。

联合验证还会加载本分支的 Orange Pi 4 Pro DSDT，与 UART7、EHCI 和 xHCI 比较资源，核对禁用节点并输出 AML 的 SHA-256。Windows 采集器额外记录 `Acpi`，可传 `-ExpectedDsdtSha256 <已核对的摘要>` 进行比对；表清单不一定列出 DSDT，采集器仍尝试直接读取。匹配只证明 DSDT 字节一致，不证明 SDC1 草案已加载、枚举成功或本次启动已完成资源交接。

## H 实机后仍需确认的所有权

H 实机日志（原始资料未随本仓库发布） 给出 Windows 接手前可参考的固件退出状态：SDCLK 停止、主控空闲、物理中断输出屏蔽，CCU 继续供应 800 kHz module clock，PG0–PG5 与 PM1 保留。它只发生在手动探针返回 Shell 前，未通过 `ExitBootServices`，没有赋予任何 Windows 组件资源所有权。原始 SDIO pending 位仍可置位，不能把屏蔽输出等同于清除卡侧事件或验证 wake。

首次 Windows 枚举的拟定边界：固件或有合法资源的平台组件负责 CCU、pinmux、PM1 与供电生命周期；SDPORT miniport 只操作分到的 SDC1 MMIO，重新初始化 host 并验证自己的命令与 IRQ 路径，不继承 EFI 卡会话，不替平台开关共享电源、不猜测 GPIO/CCU 地址。确认 `_HID` 和平台所有者之前不安装包、不启用节点。冷启动首次枚举与 D-state/睡眠恢复分别验收；前者通过也不代表后者成立。

### 板端 Linux 活动设备树核对（2026-12-12）

通过 SSH 只读查看 `6.6.98-sun60iw2` 的设备树和驱动链接；`/boot/edk2_stamp` 在场。以下是该次启动的声明和绑定，不是 Windows 资源授权：

| 资源 | 板端证据 | Windows 首次启动的约束 |
| --- | --- | --- |
| SDC1 时钟、主控复位和引脚状态 | `4021000.sdmmc` 绑定 `sunxi-mmc`；DT 声明八个时钟名：`osc24m`、`pll_periph`、`pll_periph_2`、`mmc`、`ahb`、`mmc_store`、`mmc_mbus`、`mmc_msi_lite`，以及 `rst` 和 `default` / `sleep` pinctrl 状态 | 不把 Linux 的依赖清单直接转成 Windows miniport 的寄存器访问。首次 400 kHz 测试仍需证明平台提供的固定时钟、主控复位释放和 pinmux 在 Windows 接管时有效。 |
| 无线上电和共享电源 | `soc@3000000:rfkill` 绑定 `sunxi-rfkill`。WLAN 子节点 `wlan_busnum=1`，声明 PM1 `wlan_regon` 和 PM0 `wlan_hostwake`；BT 子节点另声明 PM2 `bt_rst_n`。两个子节点均声明 `axp8191-bldo5` 和 `axp8191-cldo1`，各 `1800000` µV | 不用切断共享轨做 Wi-Fi 单独复位，也不碰 BT 的 PM2。PM1 的平台归属、时序和对 Wi-Fi ROM 状态的影响仍须另证。设备树电压是配置值，不是引脚实测。 |
| 中断与恢复 | SDC1 `interrupts` 为 `<0 162 4>`；WLAN 子节点另有 `wakeup-source`。此次主控和两个 SDIO 功能的 `power/runtime_status` 均为 `unsupported` | 不把 PM0 当成主控 IRQ 或已证实的 Windows 唤醒源；这次只读核对未执行 runtime suspend 或恢复，不能替代 Windows D-state 测试。 |

上板顺序不变：取得正式 `_HID` 和平台所有权确认后，先验证冷启动 PnP 和分配资源，再用匹配的 KD 符号记录主控命令完成与 SDIO 带内通知的独立计数，最后单独验证卡侧初始化和电源状态转换。本次未修改板端引脚、时钟、供电或启动文件。

**另一路 32 kHz 参考时钟（2026-12-12）**：本地 v1.3.2 原理图 PDF 第 6 页列出 `X32KFOUT` 和 `AP-CK32K-OUT`，第 21 页 WLAN/BT 模组部分列出同名网络和 `LPO` 引脚。板端活动 DT 的 `ext32k_clk/clock-frequency` 为 `00 00 80 00`（32768 Hz）；但 `rfkill/wlan` 和 `rfkill/bt` 下的 `clocks`、`clock-names` 属性实际均为零长度，不能据此将这个节点认定为模组的时钟提供方。本次没有取得引脚波形或已启用的输出门控证据。厂商询问稿现在单列 LPO 的装配、来源、启用责任、相对 WL-REG-ON 的时序及共享影响。该参考时钟不是 SDC1 的模块时钟或 SDCLK；不由 SDPORT miniport 推测开启，也不从 H/T 的枚举成功推断持续供时。

**Linux 时钟框架补测**（板端 `2026-12-11T21:16:32+00:00`，北京时间 12 月 12 日）：`7090000.rtc_ccu` 绑定 `sun60iw2-ccu-rtc`。`clk_summary` 显示 `ext32k-gate` 和 `osc32k` 报告 32768 Hz 且硬件状态为 `Y`；`rtc-32k-fanout` 的父时钟是 `rtc32k`，虽然也报告 32768 Hz，但 enable/prepare count 均为 0，硬件状态为 `N`，没有列出消费者。随后同次 Linux 启动仍可见 F1/F2 绑定 `aicwf_sdio`/`aicbsp_sdio`，`wlan0` 的 `operstate` 为 `up`。本地 vendor `ccu-sun60iw2-rtc.c` 将这个 fanout 描述为调试时钟；不能仅凭名称把它等同于模组引脚。这个结果区分了标称频率与输出使能，但并非模组 LPO 波形、Linux 冷启动/恢复时序或 Windows 供时的证据。未操作时钟门控，也未执行睡眠或复位。

### 公开实现对照（2026-12-11）

- `Kiril-Donec/windows-opi4pro` 固定提交 `7405c14c09eb31773a9e67f8338ef9d0c878c378`：`A733AcpiDxe.c` 为 SDC0 (`0x04020000`, GSIV 193) 发布 `AWIN0001`，对应 `A733SdMmc.inf` 也只匹配该 ID。这是同 SoC 主控的参考实现，不证明 `AWIN` 已登记或获授权，也不构成 SDC1 的 ID 分配。
- `by-ai-for-ai/edk2-a733` 固定提交 `e28e1ccf36f098767fb32d50099c841bb44f245b`：`OrangePi4ProBoardLib.c` 中 `HasWifiAic8800=FALSE`、`WifiReset=A733_PIN_NONE`。通用 `AicDxe.c` 的 `ExitBootServices` 回调取消轮询，并对碰过的卡执行复位脉冲；这是其他板型的固件参考，不是 4 Pro 的 Windows 接管证据。不移植其他板的共享时钟/复位写入。

4 Pro 后续验证应把卡复位、主控复位和 Windows 首次重新枚举分别取证，不能从 H 日志推断 Windows 接手时卡已回到 Boot ROM，也不能假定 F0 `0xF2` 配置跨复位保留。两份源码均未解除正式 `_HID` 或平台资源所有权门槛。

### 复位取证边界

| 事件 | 应记录什么 | 不据此推断 |
| --- | --- | --- |
| SDPORT `SdResetHost(SdResetTypeAll)` | SDC1 `GCTRL` 复位完成，主控回到识别配置；mock 验证成功、超时、恢复期间均不提交卡命令 | 卡被复位、固件退出或 F0 配置清空 |
| SDIO 卡 I/O reset | 独占总线所有者提交的实际 CCCR reset 命令与传输结果，再记录 CMD5 ready、F1/F2 枚举、IOEx 与块长 | ROM 状态或 AIC 厂商寄存器复位；CMD0 单独出现不是这一步的证据 |
| AIC 卡是否回到 Boot ROM | 复位方式及相应的 ROM 身份/协议确认；F0 `0xF2` 是否保留需单独的厂商支持读回或功能证据 | Windows PDO 枚举或 F0 写入 R5 本身足以证明 |

本轮只新增主控 mock：验证显式的 F0 CCCR reset CMD52 参数及 R5 透传，没有让 miniport 自动执行卡复位，没有实测卡复位。Microsoft 的 SD 功能驱动限制仍适用，F1 子驱动不负责这些 F0 访问。

## Windows 首次枚举取证

主控包可以先在开发机离线校验。从工作区根目录运行 `./drivers/wifi/aic8800/host/build.ps1 -ValidatePackage`，会重新运行 host mock、构建 ARM64 `.sys`，并在 `build/a733-sdhost-catalog-validation/` 的独立子目录生成 INF/SYS/CAT。Inf2Cat 使用 `10_GE_ARM64` 目标；通过仅说明这份验证包能够生成目录文件，不代表已签名、可加载或能够启动 SDC1。

验证 INF 只匹配合成的 `ROOT\A733SDC1PACKAGEVALIDATION`，不匹配任何 ACPI/PCI 节点。不创建这个 ROOT 设备，也不在板上安装或暂存该包。正式 host INF 需等合法 `_HID`、平台资源接管和实际 Windows 枚举验收方案确认；不能把验证 ID 当成正式 `_HID`，也不能用标准控制器兼容 ID 代替。

本地回归：`SdSetBusWidth` 在主控命令、卡或数据线仍忙，或软件仍有请求/PIO 待处理时拒绝切换。写入后校验 `WIDTH`；读回不符则停止新请求，保留带内 SDIO 中断，等待总线层执行恢复。Mock 覆盖忙状态零写入、4-bit 写入被丢弃、故障时拒绝 CMD52 及 host 全复位后重试。Host ARM64 构建和验证包 Inf2Cat 通过。全复位只恢复主控，不代表卡侧总线宽度已同步；未在 UEFI 或板端 Windows 验证 4-bit，首次实机验收仍从 1-bit / 400 kHz 开始。

`collect-sdc1.cmd`、`collect-sdc1.ps1` 和 `Sdc1Evidence.psm1` 放在同一目录。双击 `.cmd` 会采集当前存在的 SD 设备、SD host 及其祖先节点，并在 `%TEMP%\a733-sdc1-evidence` 写入一份新的 JSON。运行时不安装驱动、不重扫 PnP、不改 ACPI 表或启动状态。没有指定正式 `_HID` 时输出 `BASELINE_ONLY`，不能据此判断 SDC1 是否存在。

指定 `_HID` 且仅找到一个候选实例时，JSON 的 `HostCandidateResources` 额外保存该实例的 `pnputil /enum-devices /instanceid … /resources` 原始输出和退出码。即使资源查询失败也保留 PnP 采集结果；不解析本地化文本，不改变枚举分类。资源已列出不等于 IRQ 已送达，也不等于时钟、电源或复位生命周期已验证。

获得正式 `_HID` 并明确 host 驱动服务名后，从 Windows `cmd.exe` 运行 `collect-sdc1.cmd -HostHid <正式HID> -ExpectedService <服务名>`（将两个占位符替换为实际值）。记录包含 PnP instance ID、硬件 ID、父节点、服务、问题代码及 devnode 状态；查询不到的属性列在 `Unavailable` 中。采集器用同一规则识别简写和 `VEN_…&DEV_…` 形式的 host 实例，随后独立核对硬件 ID；实例匹配不等同于设备身份已验证。

诊断顺序是：匹配 ACPI host → 核对 devnode 启动状态和服务 → 核对 `SD\VID_C8A1&PID_0082` 与 `SD\VID_C8A1&PID_0182` 是否各出现一次且祖先链到达该 host。`SDIO_FUNCTIONS_ENUMERATED` 只表示这两个设备节点出现，不表示子设备驱动已绑定、SDIO 中断可用或芯片固件已启动；同型号设备若明确属于另一 host 不计入，链路缺失或硬件 ID 与预期格式不一致时不报通过。对 `HOST_NOT_ENUMERATED` 要继续区分 AML 未加载、节点被禁用和 `_HID` 不匹配，不能只凭 PnP 快照下结论。

主控实例前缀匹配后，还须有与 `_HID` 对应的 `ACPI\<HID>` 或 `ACPI\VEN_<VID>&DEV_<产品号>` 硬件 ID。缺失、冲突或重复节点不能判通过。SDIO 子设备要求唯一的精确硬件 ID，且父链确实到达目标主控；无驱动的子设备仍可作为枚举证据。

在开发机使用 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\test-sdc1-evidence.ps1` 可复现 29 项合成测试，覆盖扩展实例 ID、重复候选、硬件 ID 不符及错误前缀。开发机无参数采集只产生基线 JSON；尚未在板载 Windows 上运行采集器。

## `_HID` 分配结论（2026-12-11）

检查 UEFI Forum 当前 PNP/ACPI ID Registry：现有 ACPI ID 列表可见 ARM Ltd. 的 `ARMH` / `ARML` 等分配，但未见 Allwinner 或 Shenzhen Xunlong 条目。不能因为 SoC 是 ARM64 就借用 `ARMH`，也不能自创 `A7330001` 一类 ID。UEFI Forum 说明 VID 必须是为实现内容的公司保留的唯一 ID；2025-01-01 起新申请应申请四字符 ACPI VID，申请须列出组织名称，代表组织的申请须由该组织发起，并经工作组批准。

因此 host `_HID` 是当前 W0 的外部阻塞项。可行路径：

1. 向 Orange Pi / Xunlong 或 Allwinner 确认他们是否已有可用于该 host 的已分配 VID，并取得该设备 product ID 的分配确认；或
2. 若实现内容的公司持有 PCI-SIG 分配的纯十六进制 Vendor ID，可核验其登记后使用该 VID；不能将 USB VID 当作 PCI VID。
3. 由实际负责该固件/驱动实现的组织申请新的 ACPI VID，再由该 VID 为 SDC1 host 分配四位 product ID。

在确认之前，ASL 继续保持离线验证、`_STA=0`，不编造 ID、不部署。向厂商确认正式 ID、IRQ、平台资源接管，以及 F0 设置与复位的关系。参考：UEFI Forum PNP/ACPI ID Registry（https://uefi.org/PNP_ACPI_Registry；列表 https://uefi.org/ACPI_ID_List）。该注册要求的核对是文档工作，不表示已向 UEFI Forum 发起申请。





**补充：PCI VID 也未能直接解锁。** PCI-SIG 的当前会员 VID 名录中未找到 Allwinner 或 Shenzhen Xunlong；PCI-SIG FAQ 说明名录是当前会员 VID 清单，未找到时应向 PCI-SIG 管理方核验。Allwinner 出现在 USB-IF 的 USB VID 清单（VID 0x1F3A），但 USB VID 不是 PCI-SIG VID，不能因为数值格式相同就用作全十六进制 ACPI `_HID`。因此 PCI VID 路径也仍待厂商/PCI-SIG 正式确认；本项目未采用该数字，也没有发出外部申请或查询。
