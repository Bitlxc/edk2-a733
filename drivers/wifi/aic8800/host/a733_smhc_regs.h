#ifndef A733_SMHC_REGS_H
#define A733_SMHC_REGS_H

/*
 * Allwinner A733 SMHC v5.3x register map, Wi-Fi controller instance SDC1.
 *
 * Provenance:
 *   - SDC1 base/size/IRQ: Orange Pi vendor Linux 6.6 DTS
 *     arch/arm64/boot/dts/allwinner/sun60iw2p1.dtsi
 *   - Common command/data register offsets: this project's
 *     SunxiMmcDxe (validated against A733 SDC0) and vendor sunxi-mmc core.
 *   - v5.3x extension offsets: vendor sunxi-mmc-v5p3x.h.
 *
 * Important: do not use this header as evidence that SDC1 is initialized,
 * powered, clocked, or pinmuxed. The Windows host miniport must obtain/map
 * resources from ACPI and own the required platform sequencing.
 */

#define A733_SMHC1_PHYS_BASE       0x04021000ULL
#define A733_SMHC1_REG_LENGTH      0x00001000UL
#define A733_SMHC1_DT_SPI_CELL     162UL /* wakeupgen DT specifier; not ACPI GSIV */
#define A733_SMHC_BUS_MAX_HZ       208000000UL /* board DTS cap; not initial rate */
#define A733_SMHC_BOOT_HZ          400000UL
#define A733_SMHC_SAFE_HS_HZ       25000000UL /* first bring-up target */

/* Common SMHC command/data register window. */
#define A733_SMHC_GCTRL            0x0000UL
#define A733_SMHC_CLKCR            0x0004UL
#define A733_SMHC_TMOUT            0x0008UL
#define A733_SMHC_WIDTH            0x000CUL
#define A733_SMHC_BLKSZ            0x0010UL
#define A733_SMHC_BYTECNT           0x0014UL
#define A733_SMHC_CMDR             0x0018UL
#define A733_SMHC_CARG             0x001CUL
#define A733_SMHC_RESP0            0x0020UL
#define A733_SMHC_RESP1            0x0024UL
#define A733_SMHC_RESP2            0x0028UL
#define A733_SMHC_RESP3            0x002CUL
#define A733_SMHC_IMASK            0x0030UL
#define A733_SMHC_MISTA            0x0034UL
#define A733_SMHC_RINT             0x0038UL
#define A733_SMHC_STATUS           0x003CUL
#define A733_SMHC_FTRGL            0x0040UL
#define A733_SMHC_FUNS             0x0044UL
#define A733_SMHC_DBGC             0x0050UL
#define A733_SMHC_CSDC             0x0054UL
#define A733_SMHC_NTSR             0x005CUL
#define A733_SMHC_FIFO             0x0200UL

/* A733/Allwinner v5.3x extensions used by timing/tuning paths. */
#define A733_SMHC_EDSD             0x010CUL
#define A733_SMHC_THLD             0x0100UL
#define A733_SMHC_DRV_DL           0x0140UL
#define A733_SMHC_SAMP_DL          0x0144UL
#define A733_SMHC_DS_DL            0x0148UL
#define A733_SMHC_SMCV             0x0300UL
#define A733_SMHC_NTDL_HS400       0x0800UL
#define A733_SMHC_V5P3_VERSION     0x050300UL

/* GCTRL bits also used in the existing firmware SMHC implementation. */
#define A733_SMHC_GCTRL_SOFT_RESET (1UL << 0)
#define A733_SMHC_GCTRL_FIFO_RESET (1UL << 1)
#define A733_SMHC_GCTRL_DMA_RESET  (1UL << 2)
#define A733_SMHC_GCTRL_HW_RESET   (A733_SMHC_GCTRL_SOFT_RESET | \
                                    A733_SMHC_GCTRL_FIFO_RESET | \
                                    A733_SMHC_GCTRL_DMA_RESET)
#define A733_SMHC_GCTRL_INTERRUPT_ENABLE (1UL << 4)
#define A733_SMHC_GCTRL_DMA_ENABLE (1UL << 5)
#define A733_SMHC_GCTRL_ACCESS_BY_AHB (1UL << 31)

/* Initial SDR clocking, validated by the standalone SDC1 UEFI probe. */
#define A733_SMHC_CLKCR_DIV_MASK   0xFFUL
#define A733_SMHC_CLKCR_CARD_ON    (1UL << 16)
#define A733_SMHC_CLKCR_LOW_POWER  (1UL << 17)
#define A733_SMHC_CLKCR_MASK_DAT0  (1UL << 31)
#define A733_SMHC_NTSR_2X          (1UL << 31)

/* STATUS flags from the vendor SMHC common header. */
#define A733_SMHC_STATUS_FIFO_EMPTY (1UL << 2)
#define A733_SMHC_STATUS_FIFO_FULL  (1UL << 3)
#define A733_SMHC_STATUS_CARD_BUSY  (1UL << 9)
#define A733_SMHC_STATUS_DATA_BUSY  (1UL << 10)

/* WIDTH uses 0 for 1-bit and 1 for 4-bit on the compatible Sunxi SMHC block. */
#define A733_SMHC_WIDTH_1_BIT        0UL
#define A733_SMHC_WIDTH_4_BIT        1UL
/* Match the UEFI identification probe; software waits are bounded separately. */
#define A733_SMHC_BOOT_TMOUT         0xFFFFFFFFUL

#endif /* A733_SMHC_REGS_H */
