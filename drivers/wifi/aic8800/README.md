# AIC8800D80 板载 Wi-Fi（Windows ARM64）

**接手先读：[后续开发说明与分阶段验收](DEVELOPMENT.md)**（2026-12-12）。下文按时间保留历史进度；H、T 独占探针已有实机证据，板端 Windows 尚未验证 SDC1 枚举。

## 目标

让 Orange Pi 4 Pro（Allwinner A733）Windows 11 ARM64 能通过板载 AIC8800D80 SDIO 无线网卡扫描并连接 Wi-Fi。USB RNDIS/外置 USB 网卡只作为开发联网与回退方案，不是本目标。

## 已有硬件证据

- 旧工作区留存的 2026-11-13 Linux 实测：`aicbsp_sdio_probe: matched chip: aic8800d80`，`wlan0` 已连 5 GHz AP；BT 是独立 UART 路径。Vendor AIC SDIO ID 表还给出 WLAN function ID `VID 0xC8A1 / PID 0x0082`（rev/BSP 侧的 ID，部署前仍须由 Windows SDIO 枚举日志复核）。
- `opi_sch_text.txt` 的 WIFI/BT-SDIO 原理图页显示 Wi-Fi 使用四位 SDIO：`WL-SDIO-CLK/CMD/D0..D3`，另有 `WL-REG-ON`、`WL-WAKE-AP`、`HOST_WAKE_W`。同一原理图将这些信号接到 SDC1/PG 组信号（已与 vendor DTS 的 `sdc1` / PG pinmux 交叉确认）。
- Orange Pi vendor Linux 6.6 DTS 已精确定位 Wi-Fi host：`sdc1` / `sunxi-mmc-v5p3x`，MMIO `0x04021000` 长 `0x1000`，DT interrupt `<0 162 4>`（wakeupgen 子域、level-high），4-bit SDIO，DTS max-frequency 208 MHz；它连到 Wi-Fi 的 PG/SDC1 信号组。Host 还依赖 `CLK_SMHC1`、`CLK_BUS_SMHC1`、存储/MBUS/MSI-lite 门控和 `RST_BUS_SMHC1`。板级覆盖启用 `sdio-irq`、SDR50/104/DDR50、keep-power。
- Vendor DTS 的 `wlan` 节点给出：`wlan_busnum=<1>`、`wlan_regon=R_PIO PM1`、`wlan_hostwake=R_PIO PM0`，供电 rail 名 `axp8191-bldo5` / `axp8191-cldo1`（标注 1.8 V）。`R_PIO` MMIO 为 `0x07025000`；现有项目 DSDT 尚无 R_PIO GPIO controller device。
- UEFI 已有 `SunxiMmcDxe`，但它只初始化 SMHC0（板载 TF 卡，`0x04020000`），不是 Windows SDIO host driver，也不证明 SDC1 已初始化。
- 当前 Windows 11 ARM64 镜像清单显示有 SD bus/port 栈，但没有适用于 A733 私有 SMHC 的功能性 host miniport；Windows 没有 AIC8800D80 WLAN 功能驱动。

## Windows ACPI 枚举边界（已核对 Windows 文档）

- A733 SMHC 是 Allwinner 私有寄存器控制器，不符合 SDA 标准 host controller 寄存器规范；因此 host 节点不能宣称 `_CID = "PNP0D40"`（该 CID 仅用于 SDA 标准兼容 host）。host `_HID` 必须使用合法且唯一的厂商 ID（需取得 PNP ID 或合法 PCI vendor ID，不能临时猜一个）；`_CRS` 描述 slot 资源，IRQ 必须是 wake-capable。Linux 已对应到 wakeupgen SPI 162：`/proc/interrupts` 的 action `mmc1` 不是 sysfs 的 `mmc_host/mmc2`。结合参考 wakeupgen 父域直传，离线草案使用 GSIV 194；Windows PnP/中断和 wake 尚未验证，不启用 `_CRS`。
- 板载 SDIO function 必须分别作为 host 的 ACPI child 出现，借 `_ADR` 与 SD bus 枚举出的 function 关联。格式为 `(slot << 16) | function`；Linux 已实测 function 1 和 2，因此 slot 0 假设下分别对应 `_ADR = 0x00000001` 与 `_ADR = 0x00000002`，但 Windows 侧 slot/function 映射仍待实测。嵌入式设备 `_RMV` 返回 0；需要的 sideband GPIO 等放在 child `_CRS`。当前尚未建立 R_PIO GPIO controller 的 ACPI 表示，因此不能先编造 GPIO resource descriptor。
- 上述是枚举契约，不代表当前 DSDT 已实现；现有表中仍无 SDC1/embedded-WLAN 节点。ACPI 节点应等 host 资源、clock/reset/pinmux/power 所有权与 Windows 实测确认后再启用。
- 依据：Microsoft Learn「Other ACPI Namespace Objects」中 “SD host controllers and devices / Embedded SD devices” 及「Device Management Namespace Objects」。控制器资源/GSI 规则仍要结合本板固件实际枚举确认，文档只定义 Windows 侧契约。

## 目标架构（不能把两层混为一个驱动）

1. **ACPI + A733 SMHC host miniport**：通过 Windows `SDPORT` miniport 契约管理 Wi-Fi 所在 SMHC 控制器（命令/响应、PIO/DMA、时钟、总线宽度、中断、卡检测/非可移除 SDIO）。ACPI 需要 host `_HID`/`_CRS`（MMIO/IRQ）并为板载 SDIO 设备提供 child node（`_ADR`/`_RMV` 及所需 sideband GPIO）。标准 SDHCI miniport 只能作为 API/项目结构参考；A733 SMHC 是私有寄存器布局，不能直接照搬寄存器操作。
2. **AIC8800D80 SDIO function / WLAN 驱动**：枚举 SDIO function 后，实现芯片上电/复位、固件装载、寄存器与数据队列，并向 Windows NDIS/WLAN 栈注册 WLAN miniport；它必须通过 Windows SD bus library/总线接口访问 function，不能直接碰 host controller MMIO。BT UART 不在本目标范围。
3. **平台资源**：ACPI 描述 host MMIO/IRQ；时钟、复位、pinmux、Wi-Fi 电源与 `WL-REG-ON` 要么由固件预先设置并保持，要么由明确描述、可安全控制的 Windows 资源管理。不可假设默认电源状态正确。

## 阶段与验收

- **W0 资源定案（进行中）**：Linux 侧已定位 SDC1 MMIO/DT IRQ、控制器版本、PG pinmux、clock/reset 依赖、SDIO 能力、AIC VID/PID 和 R_PIO GPIO/供电节点。剩余是转译为 Windows ACPI `_CRS`/GSI/两个 child `_ADR`，确认实际 Windows 的 PnP/ACPI 枚举结果，并从 SDIO CIS/Windows 日志复核两条 function 的枚举和匹配。
- **W1 host 最小枚举**：ARM64 host driver 可构建、签名测试安装；Windows 能枚举 SDIO function，日志里能读到 CCCR/CIS；不宣称 WLAN 已可用。
- **W2 芯片启动**：控制 `WL-REG-ON` / 电源时序，下载经许可的固件，完成 AIC 芯片初始化与基本 SDIO 收发。
- **W3 WLAN 接入**：NDIS/WLAN miniport 可见、扫描 SSID、关联并获取 DHCP 地址；最后验证断连/重连、冷启动、睡眠/恢复（若平台支持）。

## 实现约束与当前阻塞

- 不在 Windows ARM64 上装 x64 驱动，不改动板上 GPU/显示驱动。
- **W0 部分完成**：已经锁定 SDC1 MMIO、DT 中断、四位总线与 v5.3x 控制器型号；`host/a733_smhc_regs.h` 是首个代码产物，只记录已溯源寄存器/基础属性。仍待核实 GSI 映射、SMHC1 时钟/总线门控/复位的 ACPI 表达、PG pinmux、R_PIO `WL-REG-ON` GPIO、实际板端 Windows 的 ACPI/PnP 当前状态与 Linux 固件快照对应的再分发授权。2026-12-11 暂存了带 `LICENSE.aic` 的 upstream U02 固件候选；芯片 revision/H 标志、候选与板端固件差异及启动流程仍须验证后才能用于硬件。
- 本开发机有 VS 2022 MSBuild、MSVC ARM64 编译器、WDK 10.0.26100.0 头文件/ARM64 库。VS 的 `WindowsKernelModeDriver10.0` 平台工具集未注册（官方样例默认构建报 MSB8020）；已用 `v143` workaround 编译并手动链接 Microsoft SDHC 参考样例为 ARM64 Native `.sys`，`dumpbin` 验证 AA64 + Native，证明可建立本地构建链。SDC1 寄存器映射有 3 个 Python 单测且通过，头文件也由 MSVC ARM64 `cl.exe /W4 /WX` 编译通过。仍需把同一方案固化到本项目驱动工程；不要用普通终端解析到的 Watcom `cl.exe`。
- 上游 Linux AIC8800 驱动只能用于理解 SDIO 协议和硬件时序；它不是 Windows 驱动，也不能直接把 Linux mac80211 代码当成 NDIS miniport。

## 参考

- Windows SD host miniport sample: https://learn.microsoft.com/en-us/samples/microsoft/windows-driver-samples/standard-sd-host-controller-miniport/
- Windows SD stack / embedded SDIO ACPI child requirements: https://learn.microsoft.com/en-us/windows-hardware/drivers/sd/sd-card-driver-stack and https://learn.microsoft.com/en-us/windows-hardware/drivers/bringup/other-acpi-namespace-objects
- Microsoft Windows driver samples: https://github.com/microsoft/Windows-driver-samples/tree/main/sd/miniport/sdhc
- Orange Pi vendor kernel DTS/controller source used for initial map: `orangepi-xunlong/linux-orangepi`, branch `orange-pi-6.6-sun60iw2`, snapshot `2ac08e8c7cdc28abbdc5c9a9dd812f887ae9c79f` (`arch/arm64/boot/dts/allwinner/sun60iw2p1.dtsi`, `bsp/drivers/mmc/sunxi-mmc-v5p3x.h`、`arch/arm64/boot/dts/allwinner/sun60i-a733-orangepi-4-pro.dts`).
- 原始板卡记录、原理图文本和厂商源码留在旧工作区，未随此分支发布。











## 当前实现进度（2026-11-30）

- **W0 资源定案：部分完成。** 已核对 Windows ACPI 对私有 SD host 与嵌入式 SDIO child 的枚举契约，并明确不使用标准-SDHCI `_CID`；板端枚举及 `_ADR` / IRQ GSIV 映射仍未在 Windows 实机验证，ACPI 资源节点尚未加入，暂不安装任何 host 驱动。
- **W1 host 工程与协议层起步。** 新增 `host/a733_smhc.c`，完成 SDPORT `DriverEntry`/callback 注册、固定单 slot 描述、保守能力集与资源范围校验；另有 `host/a733_smhc_protocol.h` 命令编码 helper。CMD5 R4（无 CRC）与 CMD52/CMD53 R5（有 CRC）被明确区分。当前实现 CMD 发出、完成/错误到 SDPORT 事件映射、短响应读取，并增加了按块执行的 PIO/FIFO 路径（每块最多 512 字节、最多 512 块），以及 SDPORT `STATUS_MORE_PROCESSING_REQUIRED` 多块交接；但 `StartTransfer` 与本芯片阈值中断的真实协作、CMD53 block/byte mode 尚未板端验证，且总线时钟/复位和完整电源操作仍未完成，所以这是**尚不能工作的 SDIO host prototype**。R2 长响应和 R1B/R5B busy 响应明确拒绝，避免伪实现。寄存器位定义来自本项目 A733 SMHC0 固件 `build/board_src/full/OrangePi4ProPkg/Drivers/SunxiMmcDxe/SunxiMmcDxe.c`，不代表 SDC1 已在板端验证。
- 可复现构建入口：`host/build.ps1`。本机 7 项 Python 单测、原生 C 编码/边界测试，以及包含 mock MMIO/SDPORT 的 callback 运行测试通过（覆盖 R4 响应、CMD timeout、读多块 MPR 续传、DATA_OVER、3 字节写填充，拒绝未实现的自动 CMD12/CMD23，以及 host reset 成功/超时、故障隔离/恢复、1/4-bit 位宽编程和 SDIO IRQ 通知）；该 mock 只验证当前驱动代码在预设事件序列下的行为，不证明真实 SDPORT 的调用次序或芯片时序。WDK/MSVC ARM64 `/W4 /WX` 编译与链接成功，`dumpbin` 确认输出为 AA64 ARM64、Native 子系统并导入 `sdport.sys!SdPortInitialize`。**尚无 INF/CAT，当前 prototype 不可安装/部署，也没有 Windows SDIO 枚举或无线功能**，不可把当前进度描述为 W1 完成。
- 本轮代码加固：`IssueRequest` 现在会在任何 MMIO 写入前拒绝 `UseAutoCmd12` / `UseAutoCmd23` 请求，因为当前原型没有实现 A733 自动停止命令引擎；mock 对两条拒绝路径确认未发出 CMD。另实现 1/4-bit `SdSetBusWidth`（8-bit 明确拒绝，编码与本地 vendor SMHC header 对照测试）；SDIO RINT bit 16 现在通过 `NotifySdioInterrupt` 通知 SDPORT，并由 `ToggleEvents(SDPORT_EVENT_CARD_INTERRUPT)` 控制；以及 `SdResetHost + SdResetTypeAll`：屏蔽并清除已知中断、复位 command/FIFO/DMA 引擎、等待自清零后恢复 AHB/PIO FIFO 访问；mock 覆盖成功、复位位卡住超时、故障隔离及成功重试恢复。复位位定义与流程参考本项目已有的 A733 SDC0 固件控制器代码，但 SDC1 实机行为仍未验证。
- 下一步：继续完善 callback mock 的错误/竞争场景；SDIO in-band IRQ 当前仅经 mock 验证，仍需板端核对通知/清除/重触发时序；接入真实 SDPORT/板端后核对命令响应→buffer-ready→StartTransfer→多块续传→data-over 的实际生命周期，再针对 CMD53 byte/block mode 收紧约束；继续补齐 bus clock 动作（先核实 CCU parent/divider 和时钟更新流程；1/4-bit bus width 已有原型实现），首轮限定 1-bit/400 kHz，在 Windows 日志中验证 CCCR/CIS 后再扩展 4-bit/高速模式。并行补齐 ACPI host/embedded child 资源设计，但在 GSIV、时钟、复位、pinmux 和 Wi-Fi 上电接管方案有证据前，不将设备节点设为可启动状态。


### 2026-11-30 板端新增证据（Linux SSH，只读）
- 已连入板端并确认 Linux `6.6.98-sun60iw2` 下 SDC1 的真实节点、资源和能力：MMIO `0x04021000/0x1000`、中断 specifier `<0 162 4>`、4-bit、208 MHz 上限、`cap-sdio-irq`。
- 实测枚举两个 SDIO function：`C8A1:0082` (function 1, class 07) 与 `C8A1:0182` (function 2, class 07)，分别绑定 Linux `aicwf_sdio` / `aicbsp_sdio`；日志报芯片 rev `0x7` / subrev `0x82`。这把目标从“单 WLAN function 的假设”更新为双 function ACPI/SD bus 规划；function 到具体固件职责需继续对源码确认。
- Linux 当前确实通过板载 Wi-Fi 连上 5 GHz AP 并获得 `本地网络地址` DHCP；链路报告 5200 MHz/80 MHz/HE。板端硬件和 Linux BSP 通路已确认正常。
- SDC1 当前 Linux 接管后的 clk_summary 为 SMHC1 400 MHz，功能/gate 与相关 MBUS 路径开启；AIC 初始化日志报告 SDIO clock 200 MHz。**仍不能据此决定 Windows 的 CCU 时钟编程、启动接管或供电/复位/pinmux 所有权。** 当前 miniport 没有设置 bus clock 的 callback/action，仍不得宣称可在 Windows 枚举。
- 本次为 SSH 只读采集；没有改板端状态。完整采集记录未公开。

### W1 枚举原型：冷启动命令、IRQ 与 CMD53 回归（2026-11-30）

- 仅接受 SDC1 `0x04021000`、至少 `0x1000` 字节 MMIO 映射；不接管 SMHC0。host reset 后清除已知 RINT 状态、选择 AHB FIFO、关闭 DMA 并启用 `GCTRL` bit 4 物理 IRQ 输出；复位超时保留故障隔离。普通命令启动及 ISR 不再清除未启用的待处理 SDIO IRQ，重新启用卡中断后可报告该事件（当前仅 mock）。CMD0 使用 `SEND_INIT` 位，发出控制器初始化时钟序列；相关寄存器位均与本地 vendor header 核对。
- CMD53 在访问 MMIO 前校验 R5、方向以及 byte/block 模式与 host 数据几何的匹配：byte 模式 count=0 代表 512 字节，block 模式 count=0 为无固定块数的传输，原型拒绝；有限块数最大 511，不把块数和字节数混用。function 的 FBR 块大小仍由 SD bus/客户端协商，host 只验证自身可见字段。
- `host/build.ps1` 验证 9 项 Python 单测、原生协议单测、SDPORT mock 和 WDK ARM64 构建。新增 mock 覆盖错误 MMIO 资源、冷启动 CMD0、CMD53 参数不一致时零 MMIO 写入、全局 IRQ enable/超时禁用、屏蔽的卡 IRQ 跨普通命令保留。尚需板端验证 FIFO 水位、短 CMD53 的 `DATA_OVER` 是否先于 `StartTransfer`、CMD7/R1b 和真实 SDPORT 时序。

### SDC1 时钟/供电接管设计（尚未部署）

- Vendor `ccu-sun60iw2.c` 与 `ccu_mp.c`：`CCU + 0xD10` bit 31 是 SMHC1 module gate，mux bits 26:24 选择 `sys24M` / `pll-peri{0,1}-{400,300}m`，`M` bits 4:0 和 `N` bits 12:8 都按 `raw + 1` 解码（该时钟采用 NO_INDEX，不是 `2^N`）。`+ 0xD1C` bit 0 为 bus gate、bit 16 为 reset release。`sys24M` 在板上由 clk_summary 报告为 24 MHz；参考 BSP 在 SDR、2x timing 下使用 `module = 2 × SDCLK`，内部 `CLKCR` divider 字段为 0。例如 400 kHz 枚举时理论需 800 kHz module，在 24 MHz 父时钟下用 30 倍总分频；这只是算术与参考寄存器模型，还没有在 UEFI/Windows 上实测。
- Vendor v5.3x clock 事务的硬件约束：停止 SDCLK，再变更 module 时钟，配置 SDR 2x timing，更新后恢复 SDCLK。`CLKCR` 改动必须通过 `CMDR` 的 update-clock-only 命令提交并有限时等待 START 清零，不能误发到卡、吞掉独立的 SDIO IRQ 或在传输中改时钟。复位、时钟门、pinmux 和 AXP8191 供电不能由未获资源的 Windows miniport 越权写入。
- 建议的首次实机顺序：先做带串口日志、可回滚的固件侧 SDC1 bring-up，确认供电/PG0–PG5/PM1 并保持电压不变，验证 400 kHz 下的 CMD5/R4（含 ready/function count）和 CMD52/CCCR，再确定如何把所需时钟控制交给 Windows。板上 WLAN/BT 共用两条已启用的 1.8 V rail，`ios` 上报的 3.30 V 未测量，不可作为电压切换依据。应先验证 Windows ACPI 资源/中断和唤醒路径，再启用 host/child，并用 Windows 确认两个 SDIO function。当前没有启用 ACPI、实现 `SdSetClock` 或安装驱动。

### W0/W1 独立 UEFI 探针（已构建、未上板）

- `firmware_probe/build.sh` 构建 `build/a733-sdio-probe/A733SdioProbe.efi`（ARM64 EFI application）。`P` 模式只读 SDC1 CCU 与 PG/PM 配置；`W` 模式要求本次启动实测供电、pinmux/PM1 前置检查通过且 SDC1 完全未被占用，才以轮询跑 1-bit / 400 kHz CMD0/5/3/7/52 并打印 CCCR、各 function CIS 指针和 MANFID。它不会操作 Wi-Fi 供电、改 GPIO、改 IRQ、加载固件或替换启动镜像；不等于 Windows 的 `SdSetClock`。
- 18 项探针 mock 路径和引脚条件断言通过，验证控制器已有占用时的拒绝、两处 CCU 寄存器的读回/恢复及命令失败停止；无真实 UEFI / 板端结果。下一次先用 `P` 模式拿冷启动寄存器值，确定是否需要单独实现上电/pinmux，再在满足条件后执行 `W`。独立 FAT 文件运行及回退边界见 `firmware_probe/README.md`。

### SDC1 IRQ 和两个 function 的验证更新

- 已排除 Linux IRQ action 命名造成的 162/163 混淆；新增 `acpi/Sdc1Lab.asl` 隔离草案和 `acpi/verify.sh`，由 ACPICA 实际求值核对 GSIV 194、MMIO、两个 `_ADR` 和 `_RMV`。三个设备全部 `_STA=0`，没有 host `_HID`，AML 不装入固件。
- 独立探针可以从 CCCR/FBR 指针定位 CIS 并读取 MANFID，记录 function 标识是显式或继承。实际卡身份仍待 `W` 上板；当前只建议先 `P` 取冷启动基线。

### 2026-12-05：短 CMD53 回归与 Windows 功能探针

- 单块 CMD53 读取可能先收到 `DATA_OVER`，且短包不会触发 RX 水位。主控原型现在把这一事件保留到 `StartTransfer`，由它读完 FIFO 后完成请求。若传输在 `StartTransfer` 后结束，仍经正常的 SDPORT 中断完成；收到提前结束且 FIFO 数据不足时返回协议错误。新增 mock 覆盖提前结束无 RX 水位、正常延后结束、FIFO 缺数据、同时出现结束和 CRC 错误。仅覆盖单块读，真实 SDPORT/硬件时序以及多块提前结束仍待上板。
- `function_probe/build.ps1` 会构建 ARM64 静态库和 KMDF PnP 探针包；探针 INF 只匹配 function 1（`SD\VID_C8A1&PID_0082`），D0Entry 打开 SD bus 接口、核对 PDO/function/CIS 身份并查询 block size，然后关闭接口。它不是 WLAN 驱动，不启用 function、不处理中断，也未在目标板 Windows 上安装验证。仍缺 SDC1 host 被 Windows 枚举、平台供电/时钟交接及实机 ACPI/IRQ 验证。
- 实机在 Linux 上重新确认 `C8A1:0082`（function 1）和 `C8A1:0182`（function 2）。原始 D80 初始化日志和固件校验记录留在旧工作区。本轮对板端只做 SSH 只读采集，`/boot/edk2_stamp` 在位。开发机 COM3 可见，尚缺独立 FAT 测试盘，UEFI `P` 冷启动快照待采集。

### Windows CMD52 卡身份检查

`function_probe/` 现在还会通过 function 0 的 CMD52 读取 CIS 中的 MANFID，要求 function 1 匹配 `C8A1:0082`、function 2 匹配 `C8A1:0182`。仅当 function CIS 明确没有 MANFID 时才查 common CIS。错误的 ID、非法指针、缺失或损坏的 tuple 及 SD bus 传输失败都不会被当成识别成功。`aic_sdio_cis.h` 由 Windows 和 UEFI 探针共同使用。Windows mock 已覆盖显式与继承 ID、错误 ID、截断 tuple、超出读取上限和请求失败。

UEFI 探针的 `W` 模式现在记录 CMD7/R1b 响应后的首次和最终 STATUS、最终 RINT，以及忙等待累计请求的微秒数。它也会在忙期间遇到控制器错误时退出。实际采样用来判断 DAT0/数据引擎忙的表现。BSP 普通命令走 COMMAND_DONE 后检查 STATUS 的路径，另有在 CQE 初始化中置位 R1b 硬件检测的代码，这两处还不足以确认普通 SDC1 命令的 busy-clear IRQ。Windows 原型仍等实机证据后补齐 CMD7/R1b 的完成处理。

### D80 Boot ROM 请求与固件来源比对

新增 `boot_protocol/`，实现 SDIO v3 启动请求与确认的编解码，包括 D80 专用头部 CRC-8、512 字节传输对齐及 1024 字节固件分块。Windows x64 向量测试、WSL GCC 地址/未定义行为检测和 ARM64 静态库构建已通过。下节记录 CMD53 请求层及模拟验证。板端尚未运行。

`linux-firmware` 的 `20261019` 标签已有 D80 U02 SDIO v6.9.1.1 的固件与 AIC 再分发许可证。四个文件与板端逐一比较，三个不同，不能据同名判定兼容或把它们加入现有板端组合。文件哈希、协议出处和后续传输所需条件见 `boot_protocol/README.md`。

### Windows function 1 身份校验与 ROM FIFO

- 正常接入使用 `AicSdioProbeVerifyPdo`。它先查询 SD bus 的 function 类型及编号，再精确匹配 PDO 的 `SD\VID_c8a1&PID_0082`（WLAN）或 `SD\VID_c8a1&PID_0182`（BSP）。重验失败会清除此前身份，只有 function 1 通过验证才允许 ROM FIFO I/O。Windows 将大部分 function 0 寄存器保留给 `sdbus`，所以直接读 FBR/CIS 的路径留给可控测试栈。实机应记录实际 PDO 硬件 ID。[Microsoft SD 标识符](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/identifiers-for-secure-digital--sd--devices) · [Microsoft SD 卡请求](https://learn.microsoft.com/en-us/windows-hardware/drivers/sd/sd-card-requests)
- TX 核对 function 块长 512、CMD52 `0x03` 流控余量和 MDL 的精确长度，再使用 CMD53 固定地址 `0x10` 写入。RX 读取 CMD52 `0x04` 状态，字节模式另读 `0x05` 的四字节单位长度，最后通过 CMD53 固定地址 `0x0F` 读取。状态 bit 7 交由未来的中断处理程序，当前只报告状态并停止本次读取。带 R5 错误、响应长度错误或传输计数不足的请求会返回诊断。上层需要串行化，从取 RX 长度到读完 FIFO 保持同一所有者，并处理聚合帧和确认超时。
- `function_probe/build.ps1` 已通过 WDK 26100 的 ARM64 静态库构建与 x64 mock。覆盖硬件 ID 不匹配及畸形值、错误 function、MDL 边界、流控等于阈值、512 字节 byte mode、三块固件写、RX 状态编码、R5 及短传输。本地 mock 从 RX 状态经 CMD53 读出一条合成读字确认并交给 ROM 解析器。
- 接入实机前仍需要 SDC1 平台上电/时钟及 CMD7、PnP/D0 入口、块长和 function enable 的管理，以及 D80 初始化。第一次板端验证仍是独立 FAT32 介质上的 UEFI `P` 模式。开发机当前只枚举到系统 NVMe 和 COM3。

### UEFI 独立引脚准备与 SDIO 枚举

- EDK2 `P` 实测 PG0–PG5 和 PM1 均处于禁用 mux，SDC1 仍在 reset，`W` 因引脚状态退出。`V` 确认 AXP8191 的 PG/PM 两路 LDO 均已启用，selector 配置为 1.8 V。
- 新增 `E` 模式并将 ARM64 `A733SdioProbeE.efi` 部署到独立 Kingston U 盘，已卸载后重挂校验。该模式在同次供电确认后，临时准备 PG0–PG5/PM1，运行 1-bit、400 kHz 枚举并恢复。新增 7 条 mock 路径通过。2026-12-06 实机截图确认 `E` 模式识别 function 1 `C8A1:0082` 和 function 2 `C8A1:0182`，`final result=0`。首次 CMD7 状态采样时已无忙，COM3 只保留启动阶段。Windows host 枚举仍待实机验证，读数见 [探针说明](firmware_probe/README.md)。

### 2026-12-06：Windows SDPORT 识别时钟与 CMD7

- `host/a733_smhc.c` 增加第一阶段 `SdSetClock`：只接受 400 kHz 和停钟（0 kHz），复用实机通过的 `NTSR` / `CLKCR` / update-clock 位定义。**前提是平台已经供应 800 kHz 的 SDC1 module clock，解除复位并准备好 VCC-PG/VCC-PM、PG0–PG5 及 PM1**；miniport 不映射或写 CCU/PMIC/PIO。拒绝活动请求、忙控制器和已启用 in-band SDIO IRQ 的同步时钟更新；保持待处理的 DAT1 状态。时钟更新错误或超时后要求成功 reset 才允许继续。
- 加入带非零 RCA 的无数据 CMD7/R1b。ISR 不等待，在 DPC 检查卡忙/数据忙与命令错误，最多主动等待 50 µs；更长的 busy 返回超时并要求复位。这个上限只用于初版枚举，不能替代完整的异步 R1b 流程。实机 EDK2 首次采样时已无忙，没有证明所有启动下都能在此限内完成。保留中途被第二次 ISR 清除的错误，避免误报成功。
- WDK ARM64 编译/链接、10 项 Python 检查与 native mock 均通过；ACPI 草案也通过 ACPICA，三个节点仍为 `_STA=0`。当前 `.sys` 是未签名的原型，不是可安装驱动包。下一步需要可回退的固件交接（只为测试启动保留已准备的 SDC1）和合法 host 绑定，再记录 Windows 实际请求的频率、电源动作、中断及两个 PDO。尚未改板端固件、ESP 或 Windows 驱动。


#### SDPORT 时钟前提核对

BSP `sunxi-mmc-v5p3x.c` 在 SDR 模式令 `mod_clk = ios->clock * 2`，板级 CCU 以 `sys24M` 为源，M 字段 29 对应 24 MHz/(29+1)=800 kHz module clock；NTSR bit 31 的 2x timing 配合 CLKCR divider=0 对应 400 kHz 卡时钟。miniport 因而将 SDPORT `BaseClockFrequencyKhz` 设为 800，`SdSetClock` 只接受 400 或 0。**这不是已实现的 Windows 平台契约。** `E`/`T` 探针结束后恢复 CCU 和 PG/PM；`H` 在成功识别且停 SDCLK 后保留平台状态，已在独立 UEFI 实机测得寄存器读回一致，见 [H 实机记录](firmware_probe/README.md#h-模式sdc1-状态保留实验2026-12-11-实机通过)。H 不经过 OS 启动，不能证明 Windows 加载时 module clock、gate/reset 和 GPIO 仍准备好。正式 `_HID`、固件至 Windows 的接管、IRQ/ACPI 资源与所有权仍未解决；不启用 SDC1 ACPI 节点、不安装本 host 原型。

#### CMD7/R1b 异步化的接口约束（2026-12-11）

WDK 10.0.26100.0 本机 `km/sdport.h` 已确认：`SDPORT_REQUEST_DPC` 要求在 `DISPATCH_LEVEL` 调用，`SdPortCompleteRequest` 的最高 IRQL 也是 `DISPATCH_LEVEL`，因此从定时器 DPC 完成请求在 IRQL 上可行。**但这还不足以安全合入定时器**：同一头文件没有给 `SDPORT_CLEANUP` 标注 IRQL 或调用期间的私有扩展生命周期保证；仅 `KeCancelTimer` 不能证明已排队的 timer DPC 不再引用扩展。异步实现必须在部署前确认 teardown/rundown 方案，并覆盖 RequestDpc、timer DPC、ISR 错误锁存和 reset 的竞争，确保一个请求只完成一次、过期 DPC 不会作用于下一条请求。当前实现仍是 DPC 内最多 50 µs 的有界轮询，不能视作异步 R1b 已完成。该发现来自本机 WDK 头文件，不是 Windows 实机行为验证。

**补充 teardown 判据**：WDK 10.0.26100.0 的 `km/wdm.h` 将 `KeFlushQueuedDpcs` 标注为最高 `APC_LEVEL`，且语义是刷新系统已排队的 DPC，而不是仅等待本 host 的一个 timer DPC。因此它只有在 `Cleanup` 的实际调用 IRQL 被可靠证明不高于 APC、且可接受全局 flush 成本时才可能作为 teardown 屏障；目前这两项均未证实，不能把它当作已成立的修复。后续优先寻找 SDPORT 的正式 Cleanup 生命周期契约或可限定到本扩展的 rundown/synchronization 方式。

### 2026-12-11：SDC1 Host `_HID` 注册路径核对

- 对照 UEFI Forum 当前 ACPI ID Registry，未找到 Allwinner 或 Shenzhen Xunlong 的登记项；不要借用 ARM 的 `ARMH`，也不要自行拼造 `_HID`。UEFI 要求 `_HID` VID 属于实现内容的公司，并说明新申请要用四字符 ACPI ID；具体申请路径和外部依赖见 `acpi/README.md`。本次只更新设计记录，没有更改/启用 ACPI、驱动或板端。
- 这把 W0 的一个模糊项收敛为明确门槛：先取得板厂/芯片厂已分配 ID 及产品号确认，或由实现组织申请 VID；之后才能生成可绑定的 host ACPI ID/INF 并进入 Windows PnP 实测。其余 W0（IRQ/GPIO/时钟/复位及 handoff）仍未解决。


### 2026-12-11：AIC function PnP probe package build

- 重跑 `function_probe/build.ps1` 成功：SDIO probe mock、D80 boot protocol tests 通过；ARM64 静态库及 KMDF ARM64 PnP probe `.sys`、INF 与 CAT 均生成，Inf2Cat 无错误/警告。产物位于 `build/aic-sdio-function-probe/package-arm64/`。
- 这是第一次在本轮验证 PnP function probe 确实进入构建链；不是可证明板载 WLAN 已工作：CAT 已生成但没有签名，探针未装到板端；Windows 当前也没有已验证的 SDC1 host/SDIO PDO 可供它绑定。`AicProbeD0Entry` 只做 function 1 身份检查和 block-size 查询后即关闭 SD bus 接口，不执行 D80 上电、固件下载、NDIS 注册或扫描。
- 同轮更新旧进度段中“无 PnP 驱动入口或安装包”的过时表述。未更改主控、ACPI、固件或板端状态。


### 2026-12-11：PCI VID 交叉核对

- 为确认能否用 PCI VID 作为 host `_HID`，检查了 PCI-SIG 当前会员 VID 名录；未找到 Allwinner 或 Shenzhen Xunlong。PCI-SIG FAQ 指引未找到的公司联系管理方核验。另核对 USB-IF 的 Allwinner USB VID `0x1F3A`，确认不能将其当作 PCI-SIG VID 用于 ACPI `_HID`。
- 目前没有可安全分配给 SDC1 的已确认 VID/Product ID；继续保持 ACPI 离线、所有 `_STA=0`。本项目没有使用 `0x1F3A`，未联系 PCI-SIG/UEFI，也未修改驱动或板端。

### 2026-12-11：本轮回归复核（本机 Windows）

- 重跑 `host/build.ps1`：11 项 Python 单元测试、native protocol test、SDPORT mock test 全通过；ARM64 WDK `.sys` 编译/链接成功。`dumpbin` 确认 `AA64` / Native。证据只覆盖构建与 mock，不代表 Windows SDPORT 加载或板端 host 枚举。
- 重跑 `function_probe/build.ps1`：D80 boot protocol tests、SDIO probe mocks 通过；ARM64 `.sys/.inf/.cat` 与目录生成成功，Inf2Cat 无错误/警告。当前 `.sys` SHA-256：`D5BE649F74383B51F33099397B159130CEA767A81076EB9E537EBD67BD24B1B1`；`.cat` SHA-256：`CF95E6B9AC913EBFCDD0C338F2157D61B86ADD34E7018E171BEEA6B68A05728E`。CAT 未签名，未安装、未部署。
- ACPI 离线验证本轮未能重跑：当前 Windows 环境没有可用的 `bash`（WSL 报 `/bin/bash` 不存在）；这不是 ACPI 测试失败，亦不能将此前记录的 ACPICA 通过当作本轮复核结果。ASL 未更改，所有节点仍保持 `_STA=0`。
- 没有更改或启动板端固件/ACPI，没有写 SPI NOR/eFuse/分区表。当前推进仍被合法 SDC1 host `_HID` 和 Windows handoff 所需 IRQ、GPIO、clock/reset/pinmux/power ownership 阻挡；不因此伪造 ID 或启用节点。

### 2026-12-11：探针 D0Entry 错误传播修复

- 复核 PnP 探针后发现：身份核验成功、但 SDIO block-size property 查询失败时，原 `AicProbeD0Entry` 仍会返回身份核验的 `STATUS_SUCCESS`，把不完整初始化报告为成功。现已改为传播 block-size 查询错误、清零缓存 block size，并将错误日志与成功日志分开。
- 重跑 `function_probe/build.ps1`：探针/boot protocol mock 均通过，ARM64 `.sys/.inf/.cat` 构建及 Inf2Cat 均通过；新 `.sys` SHA-256 为 `6EACD235EA61FBC150825350328BDF5B5311703CA8B558287F67A43B355C1AF0`。这是本地构建验证，未安装或部署，也没有板端行为证据。


### 2026-12-11：暂存可再分发 U02 固件候选

- 在临时下载目录找到此前用于比对的四个 upstream `linux-firmware` `20261019` tag 二进制，逐文件 SHA-256 与记录的上游摘要吻合；将未修改文件复制到 `firmware/u02/`，并从上游同一 tag 保存 `LICENSES/LICENSE.aic` 为 `LICENSE.aic`。
- 新增 `firmware/u02/README.md` 记录来源、使用范围与板上快照差异，新增 `verify.ps1` 固定校验四个文件的摘要。校验脚本本轮通过。
- 这只解决一个开发资产/再分发许可门槛：固件尚未接入 `.sys` 构建或安装包，Windows 尚未识别硅片 revision/H flags，芯片启动协议、固件握手和 WLAN NDIS 路径仍未实现/验证；严禁据此直接上板下载固件。

### 2026-12-11：芯片版本解码与 U02 固件 fail-closed 选择器

- 增加可移植模块 `boot_protocol/aic_d80_firmware.[ch]`：按已保存的 Orange Pi BSP 读取格式解码 chip revision、H 标志与 subrevision；只在非 H 的 revision `0x03`/`0x07` 时选择当前已暂存的普通 U02 集合。H-U02、U01、D80 U04、无效标志和未知 revision 均拒绝，避免将不匹配镜像误用于芯片。
- 增加 native 测试覆盖板端已记录向量 `rev=0x07/subrev=0x82/H=0`、H 变体拒绝、U01/U04/未知版本拒绝。`function_probe/build.ps1` 已把新模块纳入 boot protocol 库并构建 ARM64；mock、boot tests、Inf2Cat 均通过。U02 firmware hash verifier 也通过。
- 当前选择器尚未由实际 SDIO function 驱动调用；Windows 下芯片信息读取、U02 载入、Boot ROM 确认及 Wi-Fi NDIS 初始化均未验证。未把固件塞入 probe 安装包，未对板端执行写操作。

### 2026-12-11：确认后推进的固件分块传输器

- 在 `boot_protocol/aic_d80_firmware.[ch]` 实现无总线依赖的镜像分块状态机：完整地址范围/对齐检查、1024-byte 分块、末尾短块、单请求 pending、严格要求对应 `WriteBlock` 成功确认后才推进 offset。ROM 非零状态、错误确认类型、协议错误和歧义失败均不推进；错误初始化会清空旧状态，避免调用方忽略失败后继续用陈旧镜像。
- Native 测试通过 2305-byte 镜像（1024/1024/257）、地址进位、短尾块、地址溢出/未对齐、并发 pending 拒绝、确认命令/ROM 状态检查及最终结束条件。`function_probe/build.ps1` 全部 SDIO mock、boot tests、ARM64 库/探针链接与 Inf2Cat 再次通过。
- 该代码尚未调用 Windows SD bus API，也未加入运行时 PnP 驱动；未尝试实际下载、自动重发或上板。后续应把此状态机接入真正的 function driver，并在明确 function enable、FIFO 接收/确认及失败复位策略后按已知 revision 上硬件验证。
- `dumpbin` 复核本轮探针产物为 `AA64` / Native，SHA-256：`D1C35DB486BC6B373ED0CEFF3067383099C35917A1ECC4D57EF31106EF952F88`。仍是未签名探针包；架构检查不构成驱动加载或板端验证。

### 2026-12-11：U02 patch-table 有界解析

- 新增无分配、显式小端的 patch-table 视图解析器：检查标签、固定头长度、类型范围、记录数上限、pair 计数与文件边界，并提取 INFO 中的 ADID/patch/reset/flag/外部 patch 元数据；拒绝缺失或重复 INFO、溢出/截断、未知类型及扩展数量不匹配。另增加 patch write iterator，按源表顺序生成 `WriteWord`，注入显式提供的 BT 配置，并在最后一个 PWRON 写后标记 500 µs 等待；只有地址和值均回显确认后才推进。
- native C 测试覆盖合成有效/损坏表；`function_probe/build.ps1` 同时运行真实 `fw_patch_table_8800d80_u02.bin` 的 C parser 与独立 Python/hash 验证。完整探针/boot tests、ARM64 库和 Inf2Cat 构建通过。
- 真实 U02 表解析为 7 条记录，INFO 给出 ADID 地址 `0x00201940`、BT patch 地址 `0x001E0000`，external patch 数为 0；iterator mock 精确走完 2874 个写请求，并验证 BT mode substitutions/延时和失败不推进。该 iterator 只生成事务、尚未由 Windows SDIO function driver 执行；固件启动和 WLAN 仍未验证。
- `dumpbin` 确认探针仍为 `AA64` / Native，SHA-256：`7D4B92CD66714EDBD686FF214949EEE977B112FFC39DA460DC7DD3614E491B45`。签名、Windows 实机枚举和 SDIO 事务执行均未验证。
