# A733 SDC1 400 kHz UEFI 枚举探针

本工具用于取得 **Windows 之前** 的板端证据：在 Orange Pi 4 Pro 上确认固件阶段的供电/引脚准备情况，以及 SDC1 能否以 1-bit、400 kHz 与板载 AIC8800D80 通信。它不是 Windows 驱动、不发布 ACPI 节点、也不提供联网。

## 构建

在 WSL 中运行（参数指向一个已有的 EDK II checkout；只读取 `MdePkg` 头文件，不改源码树）：

```sh
bash 'drivers/wifi/aic8800/firmware_probe/build.sh' /path/to/edk2
```

需要 `clang`、`lld-link`、`llvm-readobj`。脚本先编译并执行 mock，再生成 `build/a733-sdio-probe/A733SdioProbe.efi`，验证 PE 为 ARM64、子系统为 EFI Application。当前本地用 EDK II `cfb93724a06ff86ff5ba971413368a7809ee42a5` 头文件通过。测试覆盖 20 条 SDIO 路径、7 条引脚准备/恢复路径和 PMIC I²C 事务。实际时钟、供电和 IRQ 需板端验证。

## 板端第一次只做 P 模式

- 不替换 `ORANGEPI4PRO_EFI.uimg`、`BOOTAA64.EFI` 或现有 Windows ESP 文件，不调整启动顺序或禁用 Secure Boot。将探针放在独立 FAT 盘的普通文件名下，在本项目 Orange Pi 4 Pro EDK2 的文件启动菜单或 Shell 中手动运行。当前固件可能因 Windows 盘的 `EDK2AUTO.TXT` 自动引导；若进不了菜单，不改 Windows 启动文件，另选不触发自动引导的隔离实验启动方式。
- UEFI 应用首先匹配本项目 `FirmwareVendor` 前缀 `Orange Pi 4 Pro EDK2 Port`；不匹配时不读写 MMIO。这是防误操作检查，不是独立的板卡身份认证。
- 在提示中按大写 `P`。该模式只读 `PG CFG0`、`PM CFG0`、`PM DATA` 和 SDC1 的两个 CCU 寄存器，**不读取未启钟的 SDC1，不写任何 MMIO**。采集 UEFI 控制台输出（串口 ConOut 若已路由可用 `COM3` 115200 8N1；否则拍屏）。`W` 要求 PG0–PG5 每个 mux nibble 为 2，PM1 mux 为 1 且 DATA bit 1 为 1。`E` 接受本板已观测到的冷启动状态，PG0–PG5 和 PM1 的 mux 都为 `0xF`，PM1 读数为低。两种状态都需要另行核实电压。

## V 模式读取两路供电设置

运行新版探针并按大写 `V`。板端 Kingston U 盘上的新版文件是 `A733SdioProbeV.efi`。`V` 通过 R_PIO 的 PL0/PL1 读取 AXP8191 地址 `0x36` 的三个寄存器。事务开始前检查 PL0/PL1 复用和空闲电平，结束后恢复并核对原 pin mux。此模式不改 PMIC 寄存器值，不接管 SDC1。它会临时切换 PL0/PL1 的 GPIO 模式以完成 I²C 读取，因此和 `P` 的纯 MMIO 读取不同。I²C 模拟测试覆盖重复 START、NACK、STOP 和总线被拉低；已在板端 EDK2 Shell 运行 `V`，下表记录用户截图中的结果。

| 输出 | 1.8 V 配置的预期条件 | Linux 实测 | EDK2 实测 |
| --- | --- | --- | --- |
| `AXP8191 LDO enable (0x21)` | bit 2（BLDO5）和 bit 3（CLDO1）均为 1 | `0xBE` | `0xBC` |
| `AXP8191 BLDO5 selector (0x2E)` | 低 5 位 `0x0D`，VCC-PG | `0x0D` | `0x0D` |
| `AXP8191 CLDO1 selector (0x2F)` | 低 5 位 `0x0D`，VCC-PM | `0x0D` | `0x0D` |

`V` 的 `PL CFG0` 读数前后一致（`0x33FF1F00`），开始前 `PL DATA=0x0000000B`。EDK2 与 Linux 的使能寄存器相差 bit 1，该差异不影响 BLDO5/CLDO1 的 bit 2/3。`V` 显示的是 PMIC 配置，实际供电电压仍需独立确认。在 2026-12-05 的 EDK2 启动中，`P` 实测 `PG CFG0=0xFFFFFFFF`、`PM CFG0=0x00FFFFFF`、`PM DATA=0`，两项 SDC1 CCU 寄存器均为 `0`。同次启动的 `W` 因引脚状态退出，未写入 MMIO。COM3 启动日志（原始资料未随本仓库发布）

## 确认供电后执行 E 模式

新版已部署到板上的 Kingston FAT32 U 盘，文件名 `A733SdioProbeE.efi`，SHA-256 为 `d3434ccdb91090f1bfd2f893fa5a68d1ee2845c1e7f1ae4aafc9921d900d5f69`。在 Shell 先用 `map -r` 和 `ls` 找到包含该文件的 `FSx:` 卷，再手动运行。本轮 COM3 日志（原始资料未随本仓库发布） 已确认从 Linux 重启到 EDK2 启动管理阶段并识别 Kingston U 盘，尚未记录新版探针的实机输出。

- 在同次 EDK2 启动中确认 VCC-PG、VCC-PM 实测均约 1.8 V，并确认 SDC1 无其他所有者，然后在应用内按大写 `E`、`Y`。V1.3.2 原理图（原始资料未随本仓库发布） PDF 第 7 页可确认网名和器件，VCC-PG 在 C15 非地端，VCC-PM 在 C21 非地端。两处均为 C0201，需用匹配板版次的 PCB 定位资料核实器件和正端，或使用同网的可达焊盘。原理图第 21 页画的是 AP6611 方案，板载 AIC 型号以实机 SDIO 枚举为准。
- 程序重读 AXP8191 使能和电压选择，在时钟和总线门控关闭且 SDC1 处于 reset、引脚符合冷启动快照时才准备 GPIO。PG0 使用 20 mA，PG1–PG5 使用 10 mA，六脚均上拉，mux 为 2。PM1 先设置低电平再切输出，拉高后等待 100 ms 并读回。这个 100 ms 是诊断等待值。正常退出和错误退出均恢复本次改动的引脚字段与 CCU，并核对读回。
- 已由外部配置 PG0–PG5 和稳定拉高 PM1 时，仍可按 `W` 直接枚举，供电和 SDC1 独占条件相同。两种模式共用同一段控制器枚举流程。

## 枚举输出

- 控制器枚举仅写 SDC1 自身的 CCU clock/BGR 及控制器窗口，采用轮询，不配置 GIC，不用 DMA，不启用 SDIO function，不下载 AIC 固件。先读 CMD5 inquiry 及 ready R4，经 CMD3/CMD7 后用只读 CMD52 打印 CCCR 字节和 function 0…N 的 CIS 指针。其后在 CIS 地址窗口内有界读取 MANFID；报告是显式标识还是继承 common CIS，并要求 function 1=`C8A1:0082`、function 2=`C8A1:0182`。这是目标卡的标识验证，不是完整 CIS 解析；不读其他功能地址空间或写卡寄存器。400 kHz 基于 `sys24M/(30*2)`；观察到响应后仍需板端时钟证据。
- `CMD7 initial STATUS` / `CMD7 final STATUS` 显示卡忙位（bit 9）和控制器数据引擎忙位（bit 10），`CMD7 final RINT` 记录最终中断状态。`CMD7 requested busy wait us` 是轮询主动请求的等待时间，不包括命令响应等待、日志开销或两次读寄存器之间的执行时间。首次采样已经释放时，无法判断此前有没有出现短忙脉冲。
- `E`/`W` 正常或错误返回都尝试恢复两个 CCU 寄存器并读回检查；仅 `H` 在双 ID 成功时保留时钟。卡的内部协议状态不一定恢复；`E`/`W` 采完日志后先冷断电重启，不直接进入 Windows 或再次运行。不要修改 `edk2_stamp` 回退机制。`final result` 为 0 表示探针完成并匹配双 function ID，不表示 Windows 枚举成功。结果名与编号对应 `a733_sdio_probe.h`；若出现 `ProbeRestoreFailed`（13），冷断电回退，不继续启动。

## H 模式：SDC1 状态保留实验（2026-12-11 实机通过）

大写 `H` 仅供将来隔离验证。它要求与 `E` 相同的供电、引脚和独占检查，先用 1-bit、400 kHz 成功识别两个 SDIO function。随后用 update-clock-only 命令停掉卡的 SDCLK，读回 `CLKCR`、`STATUS`、`CMDR`、`IMASK`、`GCTRL` 与 `RINT`。只有卡时钟与 DAT0 mask 均清零、没有忙状态或未结束的命令、DMA/主控中断均关闭且没有主控错误时，才保留 PG0–PG5 mux 2、PM1 高、800 kHz 模块时钟及 SDC1 门控/复位释放状态。停钟期间不清除独立的 SDIO 卡中断标志。忙、超时、主控错误或读回不符均走原有恢复路径。`E` 和 `T` 仍恢复，`W` 不接管引脚、供电或 CCU。

H 模式的验收字段和失败恢复已通过本地 mock，ARM64 EFI 应用已构建，**未部署、未上板**。这些字段只反映控制器读回，不能替代实测引脚时钟，也不表示卡回到冷启动状态。未明确安排隔离验证前不要实际运行 `H`；验证结束须冷断电，不接着启动 Windows 或 Linux。项目当前的 ACPI 节点仍全部 `_STA=0`，SDPORT host 不会被绑定；合法 host HID、IRQ 路由、CCU/GPIO/PMIC 生命周期和 Windows PnP 资源所有权仍未解决。

安排现场验收后，先确认两路实测 1.8 V、SDC1 独占，并使用包含 `H selected: isolated SDCLK stop and retention test.` 记录的新版独立 EFI。测试盘准备好后，在 UEFI Shell 用 `map -r` 找到正确的 FAT 卷，在该卷运行 `A733SdioProbeH.efi >a A733-SDIO-H.log`，按大写 `H`、`Y`，等待返回 Shell 后冷断电。不要覆盖测试盘上的 T 模式实测版本或现有启动文件。每次使用独立的日志，不拼接旧记录。

从工作区执行 `python drivers/wifi/aic8800/firmware_probe/check_h_log.py <日志路径>`。`H_LOG_PASS`（退出码 0）表示同一份 H 日志中的双 function 身份、停钟后主控状态及保留的 CCU/引脚读回一致；`H_PROBE_FAILED`（1）表示探针明确报告失败；`H_LOG_UNVERIFIED`（2）表示缺失、截断、顺序错误或字段矛盾。PMIC 配置和寄存器读回不等于物理测量；检查器也无法验证冷断电或 Windows 接管。

测试时 U 盘文件名为 `h.efi`，SHA-256 `A33CAC9010E039CA1C0E78235CD51473D1972E22CA4F7F8A919D286BE14214E1`；从 Linux 只读取回 h.log（原始资料未随本仓库发布）。日志确认 CMD5 `0x20FFFF00 -> 0xA0FFFF00`、F1 `C8A1:0082`、F2 `C8A1:0182`。停钟后 `CLKCR=0`、`IMASK=0`，命令/数据空闲；CCU module `0x8000001D`、gate/reset `0x00010001`、PG mux 和 PM1 保留。原始 `RINT=0x00010000` 是 SDIO pending 位，不是已验证的 IRQ 交付，也不应写成所有 pending 位均已清除。

离线验收还核对 CMD5 的 ready/function count/OCR、CMD3 RCA/R6、CMD7 R1b/忙等待与 CCCR 读回顺序。H/T 共 13 项合成日志单测通过；两份归档原始日志分别为 `H_LOG_PASS` 和 `T_LOG_PASS`。本次仅改证据检查与记录，未修改 EFI 或驱动包。

## T 模式：隔离验证 D80 初始化（2026-12-11 实机通过）

`T` 使用与 `E` 相同的板卡、电源和冷启动独占检查。只有识别到 Function 1 `C8A1:0082` 和 Function 2 `C8A1:0182`，且 CCCR `IOEx` 为 0，才会执行易失性卡寄存器写入。它设定并读回 F1 块长 512，启用 F1 并限定最多 100 次读取 `IORx` 等待就绪，然后执行 F0 `0xF2 <- 0x7F`，等至少 1 ms 再执行 F1 `0x07 <- 1`。各步错误即停，不重发，不写可选的 F0 `0xF1`，不下载固件。`E` 和 `H` 不执行这些卡寄存器写入。

探针尝试恢复时钟、门控、复位与引脚，并验证恢复结果；**不会恢复芯片内部寄存器**。计划内上板时，应从独立 FAT32 介质启动该 EFI 文件，先确认两路实测 1.8 V 且 SDC1 独占，再按大写 `T` 和 `Y`。保存 `F1 block length readback`、`CCCR IORx after enabling F1`、两条厂商 CMD52 的 `argument` / `R5`、`final result` 以及引脚恢复输出。无论成功还是失败，采完日志都冷断电，不接着启动 Windows 或 Linux，也不使用 `H` 交接。

本地新增 6 个 T 模式 mock 场景，覆盖成功、身份不符、已有功能启用、块长读回不符、F1 未就绪、F0 R5 错误及退出恢复。ARM64 EFI Application 构建通过。即使将来 T 实机通过，也只证明这些命令在 UEFI 独占、1-bit、400 kHz 环境下成立；不证明配置能跨 Windows 接管或设备复位保留，也不提供 Windows 侧的 F0 操作实现。

实测时测试盘上的文件名是 `A733SdioProbeT.efi`，当时的 SHA-256 为 `ED67E5459FAF6B69C4F302F1ED1A21AADA38E608911B753DAF60065292922252`。该哈希只标识已测版本，不标识后续重建的 `build/a733-sdio-probe/A733SdioProbe.efi`。只有确需复测且满足上面的供电和独占前提时，才在 EDK2 Shell 用 `map -r` 找到该盘，运行 `A733SdioProbeT.efi >a A733-SDIO-T.log`。提示也会重定向；按大写 `T`、大写 `Y`。等待程序返回 Shell 后冷断电，不在该会话启动任何系统。每次保留一份独立日志，不把不同运行拼在一起。

从工作区根目录执行 `python drivers/wifi/aic8800/firmware_probe/check_t_log.py <日志路径>`。退出码 `0` 表示日志字段一致，`1` 表示探针明确报告失败，`2` 表示日志缺失、截断或字段矛盾，不能判通过。若未跑到 `final result`，保留完整日志供排查，不能把退出码 `2` 当作硬件失败。检查器只读取文件，不能证明实际电压、冷断电或 Windows 接管；单测使用合成日志，不是实机结果。

### T 模式实机证据（2026-12-11）

- 用户回到 Linux 后，从 Kingston 测试盘只读取回原始日志（原始资料未随本仓库发布），传输前后 SHA-256 一致，检查器返回 `T_LOG_PASS`。测试盘 FAT 时间戳不是本次测试日期的依据。
- 在 UEFI 独占、1-bit、400 kHz 条件下识别 F1 `C8A1:0082` 和 F2 `C8A1:0182`。F1 块长读回 `0x0200`，启用后 `IORx=0x06`，其中 bit 1 置位，满足 F1 就绪条件；该值不表示探针启用了 F2。
- 五组 CMD52 R5 均无协议错误位。F0 `0xF2 <- 0x7F` 的 R5 为 `0x0000107F`，F1 `0x07 <- 1` 的 R5 为 `0x00001001`。探针恢复阶段及 `final result` 均为 `0`，PG/PM mux 日志与初值一致。
- PMIC 日志证明两路已启用并设为 1.8 V，不是实际电压测量记录。T 不下载固件、不验证 Windows 接管，也不能替代 Windows 总线所有者的 F0 操作。没有复测需求时不必重跑。

## E 模式实机结果（2026-12-06）

用户提供的两张 EDK2 屏幕截图确认 `final result=0`，两路 I/O function 均已识别。Function 1 的 CIS 指针为 `0x1011`，ID `C8A1:0082` 继承自 common CIS；function 2 的 CIS 指针为 `0x1042`，显式 ID 为 `C8A1:0182`。Common CIS 指针为 `0x1000`。CCCR 读回 `0x00=0x43`、`0x02=0x00`、`0x03=0x00`、`0x07=0x40`、`0x08=0x1F`。

`CMD3 R6=0x390B0000`，`CMD7 R1b=0x00001E00`。CMD7 初次与末次 `STATUS` 均为 `0x00003906`，卡忙和数据忙位在首次采样时已清零，探针请求等待 `0 µs`。最终 `RINT=0x00010000` 是 SDC1 的原始 SDIO 中断位，Windows 侧中断路由仍待验证。`PG CFG0` 和 `PM CFG0` 分别恢复为 `0xFFFFFFFF` 和 `0x00FFFFFF`，且程序的 CCU 和引脚恢复检查均通过。

COM3 留存文件结束于 `BdsWait(2)`，未收录此次枚举。CMD5 响应原值、物理电压读数和总线频率测量均未留档。停在本次 `FS0:\>` 提示符时，可在键盘按 Page Up 查看已经输出的屏幕历史。若后续需要保留完整原文，冷断电后再经 EDK2 Shell 使用 `A733SdioProbeE.efi >a A733-SDIO-E.log`。重定向时应用提示也进入日志，按大写 `E`，再按大写 `Y`。日志会落到当前 FAT32 目录。

本工具依据本工程 A733 BSP 参考树的 `ccu-sun60iw2.c` / `ccu_mp.c`、`sunxi-mmc-v5p3x.c` 与 6.6 快照 `2ac08e8c7cdc28abbdc5c9a9dd812f887ae9c79f` 的 `bsp/drivers/pinctrl/{pinctrl-sun60iw2.c,pinctrl-sun60iw2-r.c,pinctrl-sunxi.c,pinctrl-sunxi.h}` 对照寄存器语义；SDIO CMD5/CMD52 和卡选择流程也与 Linux MMC core `sdio_ops.c` / `mmc_ops.c` 交叉核对。本工具没有复制内核实现代码。
