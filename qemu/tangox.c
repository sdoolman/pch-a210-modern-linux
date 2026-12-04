/*
 * QEMU Tangox / Sigma Designs SMP8643 Machine Model
 *
 * Copyright (c) 2026 Antigravity Team
 *
 * Target: Popcorn Hour A-210 (Sigma Designs SMP8643 ES3 / Tango3, MIPS 74Kf)
 *
 * Models physical Popcorn Hour A-210 silicon fidelity:
 *  - MIPS 74Kf rev 0x00019749 (FPU-less, 32 KB 4-way VIPT I$/D$, 32-byte lines)
 *  - Sigma Designs SMP8643 ES3 Chip ID (0x8643 / 0x0003)
 *  - Exact 27 MHz XTAL + PLL0/PLL1/PLL2/premux/sysmux/cleandiv clock tree
 *    (CPU = 661.5 MHz, SYS = 330.75 MHz, zero clk-divider warnings)
 *  - Memory map:
 *      0x00000000 - 0x03FFFFFF : 64 MB DSP DRAM window (CPU writes dropped, reads 0)
 *      0x04000000 - 0x0FFFFFFF : 192 MB DDR2 System RAM (no holes)
 *      0x00060000 - 0x00061FFF : 8 KB persistent On-Chip LRAM (survives warm reset)
 *      0x40000000 - 0x4FFFFFFF : CS0-CS3 Flash window
 *  - Hardware Watchdog (0x1FD00 / 0x1FD04) driven by 27 MHz crystal with byte &
 *    32-bit access support, triggering warm reset with silicon guards for
 *    CPU_remap[0] == 0x1FC00000 and LRAM[0x1950] (LR_CPU_BOOTSEL) != 0
 *  - Dual-bank 64-line Tangox INTC (level + edge status/rawstat/cfg registers)
 *  - Dynamic GBUS Crossbar DMA address translation via CPU_remap[2..7]
 *  - Aurora NB8800 Gigabit Ethernet MAC + Vitesse VSC8601 RGMII PHY (MDIO 1)
 *    with asynchronous timer-driven TX DMA completion & RGMII PAD_MODE strap
 *  - Integrated Tangox USB 2.0 EHCI (0x21400, IRQ 40), USB 1.1 OHCI (0x21500,
 *    IRQ 39), USB PHY (0x21700), and Synopsys DWC SATA0/SATA1 + SATA PHY stubs
 *
 * SPDX-License-Identifier: MIT
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/units.h"
#include "hw/clock.h"
#include "hw/mips/mips.h"
#include "hw/mips/bios.h"
#include "target/mips/cpu.h"
#include "hw/irq.h"
#include "hw/char/serial.h"
#include "sysemu/sysemu.h"
#include "sysemu/reset.h"
#include "sysemu/runstate.h"
#include "sysemu/dma.h"
#include "hw/boards.h"
#include "hw/loader.h"
#include "elf.h"
#include "hw/sysbus.h"
#include "hw/qdev-properties.h"
#include "hw/usb/hcd-ehci.h"
#include "hw/usb/hcd-ohci.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "net/net.h"

#define TANGOX_XTAL_HZ        27000000ULL
#define TANGOX_CPU_HZ         661500000ULL
#define TANGOX_SYS_HZ         330750000ULL

#define TANGOX_DSP_BASE       0x00000000ULL
#define TANGOX_DSP_SIZE       (64 * MiB)

#define TANGOX_RAM_BASE       0x04000000ULL
#define TANGOX_DEFAULT_RAM    (192 * MiB)

#define SYS_BLOCK_BASE        0x00010000ULL
#define SYS_BLOCK_SIZE        0x00010000ULL

#define HOST_BLOCK_BASE       0x00020000ULL
#define HOST_BLOCK_SIZE       0x00010000ULL

#define TANGOX_EHCI_BASE      0x00021400ULL
#define TANGOX_OHCI_BASE      0x00021500ULL
#define TANGOX_USB_PHY_BASE   0x00021700ULL

#define CPU_BLOCK_BASE        0x00060000ULL
#define CPU_BLOCK_SIZE        0x00010000ULL
#define TANGOX_LRAM_SIZE      0x00002000U  /* Exact 8 KB On-Chip LRAM */

#define UART0_BASE            0x0006C100ULL

/* Bootloader argv staging in low LRAM (below LR_STACKTOP 0x0900) */
#define TANGOX_BOOT_ARGV_OFF  0x0100U
#define TANGOX_BOOT_ARGV_KVA  (0xA0060000U + TANGOX_BOOT_ARGV_OFF)

#define TYPE_TANGOX_EHCI      "tangox-ehci-usb"

typedef struct TangoxCpuBlockState TangoxCpuBlockState;

typedef struct TangoxResetData {
    MIPSCPU *cpu;
    TangoxCpuBlockState *cpu_block;
    uint64_t entry;
    const char *cmdline;
    bool warm_boot;
} TangoxResetData;

/* -------------------------------------------------------------------------
 * Tangox EHCI SysBus Subclass (capsbase = 0x00, opregbase = 0x10)
 * Matches Sigma SMP8643 USB 2.0 EHCI register layout at 0x00021400
 * ------------------------------------------------------------------------- */
static void tangox_ehci_class_init(ObjectClass *oc, void *data)
{
    SysBusEHCIClass *sec = SYS_BUS_EHCI_CLASS(oc);
    DeviceClass *dc = DEVICE_CLASS(oc);

    sec->capsbase = 0x00;
    sec->opregbase = 0x10;
    set_bit(DEVICE_CATEGORY_USB, dc->categories);
}

static const TypeInfo tangox_ehci_type_info = {
    .name          = TYPE_TANGOX_EHCI,
    .parent        = TYPE_SYS_BUS_EHCI,
    .class_init    = tangox_ehci_class_init,
};

static void tangox_register_types(void)
{
    type_register_static(&tangox_ehci_type_info);
}
type_init(tangox_register_types)

/* -------------------------------------------------------------------------
 * CPU Block (8 KB Persistent LRAM, INTC Level+Edge, Timer0/1, Remap)
 * ------------------------------------------------------------------------- */
struct TangoxCpuBlockState {
    MemoryRegion mmio;
    qemu_irq parent_irq;        /* Cascaded to MIPS CPU HW IRQ 2 */

    /* 8 KB Persistent On-Chip LRAM (0x00060000 - 0x00061FFF) */
    uint8_t lram[TANGOX_LRAM_SIZE];

    /* INTC State (64 lines: low 0..31, high 32..63) */
    uint32_t irq_line_lo;
    uint32_t irq_soft_lo;
    uint32_t irq_enable_lo;
    uint32_t edge_raw_lo;
    uint32_t edge_rise_lo;
    uint32_t edge_fall_lo;

    uint32_t irq_line_hi;
    uint32_t irq_soft_hi;
    uint32_t irq_enable_hi;
    uint32_t edge_raw_hi;
    uint32_t edge_rise_hi;
    uint32_t edge_fall_hi;

    /* Timer0 & Timer1 State */
    uint32_t timer0_load;
    uint32_t timer0_ctrl;
    QEMUTimer *timer0;

    uint32_t timer1_load;
    uint32_t timer1_ctrl;

    /* Persistent GBUS Crossbar Remap State (survives warm watchdog resets!) */
    uint32_t remap[8];
};

static inline uint32_t tangox_intc_rawstat_lo(const TangoxCpuBlockState *s)
{
    uint32_t edge_mask = s->edge_rise_lo | s->edge_fall_lo;
    uint32_t inv_level = s->edge_rise_lo & s->edge_fall_lo;
    uint32_t level_stat = (s->irq_line_lo ^ inv_level) & ~edge_mask;
    uint32_t edge_stat = s->edge_raw_lo & edge_mask;
    return level_stat | edge_stat | s->irq_soft_lo;
}

static inline uint32_t tangox_intc_rawstat_hi(const TangoxCpuBlockState *s)
{
    uint32_t edge_mask = s->edge_rise_hi | s->edge_fall_hi;
    uint32_t inv_level = s->edge_rise_hi & s->edge_fall_hi;
    uint32_t level_stat = (s->irq_line_hi ^ inv_level) & ~edge_mask;
    uint32_t edge_stat = s->edge_raw_hi & edge_mask;
    return level_stat | edge_stat | s->irq_soft_hi;
}

static void tangox_cpu_block_update_irq(TangoxCpuBlockState *s)
{
    uint32_t status_lo = tangox_intc_rawstat_lo(s) & s->irq_enable_lo;
    uint32_t status_hi = tangox_intc_rawstat_hi(s) & s->irq_enable_hi;
    qemu_set_irq(s->parent_irq, (status_lo || status_hi) ? 1 : 0);
}

static void tangox_intc_set_irq(void *opaque, int irq, int level)
{
    TangoxCpuBlockState *s = opaque;

    if (irq >= 0 && irq < 32) {
        uint32_t bit = 1U << irq;
        bool old_lvl = (s->irq_line_lo & bit) != 0;
        bool new_lvl = level != 0;
        if (new_lvl) {
            s->irq_line_lo |= bit;
            if (!old_lvl && (s->edge_rise_lo & bit) && !(s->edge_fall_lo & bit)) {
                s->edge_raw_lo |= bit;
            }
        } else {
            s->irq_line_lo &= ~bit;
            if (old_lvl && (s->edge_fall_lo & bit) && !(s->edge_rise_lo & bit)) {
                s->edge_raw_lo |= bit;
            }
        }
    } else if (irq >= 32 && irq < 64) {
        uint32_t bit = 1U << (irq - 32);
        bool old_lvl = (s->irq_line_hi & bit) != 0;
        bool new_lvl = level != 0;
        if (new_lvl) {
            s->irq_line_hi |= bit;
            if (!old_lvl && (s->edge_rise_hi & bit) && !(s->edge_fall_hi & bit)) {
                s->edge_raw_hi |= bit;
            }
        } else {
            s->irq_line_hi &= ~bit;
            if (old_lvl && (s->edge_fall_hi & bit) && !(s->edge_rise_hi & bit)) {
                s->edge_raw_hi |= bit;
            }
        }
    }
    tangox_cpu_block_update_irq(s);
}

static void tangox_timer0_cb(void *opaque)
{
    TangoxCpuBlockState *s = opaque;
    if (s->timer0_ctrl & 0x80) { /* Timer enabled (bit 7 in smp8640-timer, or bit 0) */
        tangox_intc_set_irq(s, 5, 1);
        timer_mod(s->timer0,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (NANOSECONDS_PER_SECOND / 100));
    } else if (s->timer0_ctrl & 0x01) {
        tangox_intc_set_irq(s, 5, 1);
        timer_mod(s->timer0,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (NANOSECONDS_PER_SECOND / 100));
    }
}

/*
 * Dynamic GBUS Crossbar -> CPU physical address translation using CPU_remap[2..7].
 * Each remap slot i (2..7) maps a 64 MB CPU physical window (i * 0x04000000) to
 * a 64 MB GBUS target window (remap[i] & 0xFC000000).
 */
static hwaddr tangox_gbus_to_phys(const TangoxCpuBlockState *cpu_block, uint32_t gbus_addr)
{
    uint32_t gbus_win = gbus_addr & 0xFC000000U;
    uint32_t offset = gbus_addr & 0x03FFFFFFU;

    if (cpu_block) {
        for (int i = 2; i < 8; i++) {
            uint32_t r = cpu_block->remap[i] & 0xFC000000U;
            if (r != 0 && r == gbus_win) {
                /*
                 * Note: prom.c maps CPU bank (i - 1) [0x04000000 * (i - 1)]
                 * via tangox_boot_remap[i]. Bank 1 = 0x04000000 (remap[2]),
                 * Bank 2 = 0x08000000 (remap[3]), Bank 3 = 0x0C000000 (remap[4]).
                 */
                return ((hwaddr)(i - 1) << 26) | offset;
            }
        }
    }

    if (gbus_addr >= 0x80000000U && gbus_addr < 0x8C000000U) {
        return (hwaddr)(gbus_addr - 0x80000000U) + TANGOX_RAM_BASE;
    }
    return gbus_addr;
}

static uint64_t tangox_cpu_block_read(void *opaque, hwaddr addr, unsigned size)
{
    TangoxCpuBlockState *s = opaque;

    /* 8 KB On-Chip LRAM: 0x0000 - 0x1FFF */
    if (addr < TANGOX_LRAM_SIZE) {
        if (addr == 0x19d8 && size == 4) {
            /* Auto-increment LR_HB_CPU heartbeat in LRAM */
            uint32_t hb = ldl_le_p(&s->lram[0x19d8]) + 1;
            stl_le_p(&s->lram[0x19d8], hb);
            return hb;
        }
        uint64_t val = 0;
        for (unsigned i = 0; i < size && (addr + i) < TANGOX_LRAM_SIZE; i++) {
            val |= (uint64_t)s->lram[addr + i] << (8 * i);
        }
        return val;
    }

    /* Unmapped window above 8 KB LRAM (0x2000 - 0xBFFF) reads as 0 on silicon */
    if (addr < 0xc000) {
        return 0;
    }

    switch (addr) {
    case 0xc500: /* CPU_time0_load */
        return s->timer0_load;
    case 0xc504: /* CPU_time0_value */
        return s->timer0_load;
    case 0xc508: /* CPU_time0_ctrl */
        return s->timer0_ctrl;
    case 0xc50c: /* CPU_time0_clr */
        return 0;

    case 0xc600: /* CPU_time1_load */
        return s->timer1_load;
    case 0xc604: /* CPU_time1_value */
        return s->timer1_load;
    case 0xc608: /* CPU_time1_ctrl */
        return s->timer1_ctrl;
    case 0xc60c: /* CPU_time1_clr */
        return 0;

    /* IRQ0 Controller (Low 0..31 & High 32..63) */
    case 0xe000: /* IRQ_STATUS (read-only!) */
        return tangox_intc_rawstat_lo(s) & s->irq_enable_lo;
    case 0xe004: /* IRQ_RAWSTAT */
        return tangox_intc_rawstat_lo(s);
    case 0xe008: /* IRQ_EN_SET */
        return s->irq_enable_lo;
    case 0xe00c: /* IRQ_EN_CLR */
        return 0;
    case 0xe010: /* IRQ_SOFT_SET */
        return s->irq_soft_lo;
    case 0xe014: /* IRQ_SOFT_CLR */
        return 0;

    case 0xe018: /* IRQ_STATUS_HI (read-only!) */
        return tangox_intc_rawstat_hi(s) & s->irq_enable_hi;
    case 0xe01c: /* IRQ_RAWSTAT_HI */
        return tangox_intc_rawstat_hi(s);
    case 0xe020: /* IRQ_EN_SET_HI */
        return s->irq_enable_hi;
    case 0xe024: /* IRQ_EN_CLR_HI */
        return 0;
    case 0xe028: /* IRQ_SOFT_SET_HI */
        return s->irq_soft_hi;
    case 0xe02c: /* IRQ_SOFT_CLR_HI */
        return 0;

    /* Edge Configuration & Ack Block (0xe200..0xe23f) */
    case 0xe200: /* EDGE_STATUS */
        return s->edge_raw_lo & s->irq_enable_lo;
    case 0xe204: /* EDGE_RAWSTAT */
        return s->edge_raw_lo;
    case 0xe208: /* EDGE_CFG_RISE */
        return s->edge_rise_lo;
    case 0xe20c: /* EDGE_CFG_FALL */
        return s->edge_fall_lo;
    case 0xe210 ... 0xe21c:
        return 0;

    case 0xe220: /* EDGE_STATUS_HI */
        return s->edge_raw_hi & s->irq_enable_hi;
    case 0xe224: /* EDGE_RAWSTAT_HI */
        return s->edge_raw_hi;
    case 0xe228: /* EDGE_CFG_RISE_HI */
        return s->edge_rise_hi;
    case 0xe22c: /* EDGE_CFG_FALL_HI */
        return s->edge_fall_hi;
    case 0xe230 ... 0xe23c:
        return 0;

    /* IRQ1 / IRQ2 mirror stubs */
    case 0xe100 ... 0xe13c:
    case 0xe300 ... 0xe33c:
        return 0;

    case 0xf000 ... 0xf01c: /* CPU_remap[0..7] */
        return s->remap[(addr - 0xf000) >> 2];

    default:
        return 0;
    }
}

static void tangox_cpu_block_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    TangoxCpuBlockState *s = opaque;
    uint32_t v32 = (uint32_t)val;

    /* 8 KB On-Chip LRAM: 0x0000 - 0x1FFF */
    if (addr < TANGOX_LRAM_SIZE) {
        for (unsigned i = 0; i < size && (addr + i) < TANGOX_LRAM_SIZE; i++) {
            s->lram[addr + i] = (uint8_t)(val >> (8 * i));
        }
        return;
    }

    /* Writes to 0x2000 - 0xBFFF are ignored (unmapped above 8 KB LRAM) */
    if (addr < 0xc000) {
        return;
    }

    switch (addr) {
    case 0xc500: /* CPU_time0_load */
        s->timer0_load = v32;
        break;
    case 0xc508: /* CPU_time0_ctrl */
        s->timer0_ctrl = v32;
        if (v32 & 0x81) {
            timer_mod(s->timer0,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (NANOSECONDS_PER_SECOND / 100));
        } else {
            timer_del(s->timer0);
        }
        break;
    case 0xc50c: /* CPU_time0_clr */
        tangox_intc_set_irq(s, 5, 0);
        break;

    case 0xc600:
        s->timer1_load = v32;
        break;
    case 0xc608:
        s->timer1_ctrl = v32;
        break;
    case 0xc60c:
        tangox_intc_set_irq(s, 6, 0);
        break;

    /*
     * Note: 0xe000 (IRQ_STATUS) and 0xe018 (IRQ_STATUS_HI) are strictly READ-ONLY
     * on SMP8643 silicon! Writing to them does NOT mask or ack any interrupt.
     */
    case 0xe000:
    case 0xe004:
    case 0xe018:
    case 0xe01c:
        break;

    case 0xe008: /* IRQ_EN_SET */
        s->irq_enable_lo |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe00c: /* IRQ_EN_CLR */
        s->irq_enable_lo &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe010: /* IRQ_SOFT_SET */
        s->irq_soft_lo |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe014: /* IRQ_SOFT_CLR */
        s->irq_soft_lo &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;

    case 0xe020: /* IRQ_EN_SET_HI */
        s->irq_enable_hi |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe024: /* IRQ_EN_CLR_HI */
        s->irq_enable_hi &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe028: /* IRQ_SOFT_SET_HI */
        s->irq_soft_hi |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe02c: /* IRQ_SOFT_CLR_HI */
        s->irq_soft_hi &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;

    /* Edge Ack & Trigger Configuration (0xe200..0xe23f) */
    case 0xe204: /* EDGE_RAWSTAT (write-1-to-clear latched edge events) */
        s->edge_raw_lo &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe208: /* EDGE_CFG_RISE */
        s->edge_rise_lo = v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe20c: /* EDGE_CFG_FALL */
        s->edge_fall_lo = v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe210: /* EDGE_CFG_RISE_SET */
        s->edge_rise_lo |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe214: /* EDGE_CFG_RISE_CLR */
        s->edge_rise_lo &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe218: /* EDGE_CFG_FALL_SET */
        s->edge_fall_lo |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe21c: /* EDGE_CFG_FALL_CLR */
        s->edge_fall_lo &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;

    case 0xe224: /* EDGE_RAWSTAT_HI (write-1-to-clear) */
        s->edge_raw_hi &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe228: /* EDGE_CFG_RISE_HI */
        s->edge_rise_hi = v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe22c: /* EDGE_CFG_FALL_HI */
        s->edge_fall_hi = v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe230: /* EDGE_CFG_RISE_SET_HI */
        s->edge_rise_hi |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe234: /* EDGE_CFG_RISE_CLR_HI */
        s->edge_rise_hi &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe238: /* EDGE_CFG_FALL_SET_HI */
        s->edge_fall_hi |= v32;
        tangox_cpu_block_update_irq(s);
        break;
    case 0xe23c: /* EDGE_CFG_FALL_CLR_HI */
        s->edge_fall_hi &= ~v32;
        tangox_cpu_block_update_irq(s);
        break;

    case 0xf000 ... 0xf01c: /* CPU_remap[0..7] */
        s->remap[(addr - 0xf000) >> 2] = v32;
        break;

    default:
        break;
    }
}

static const MemoryRegionOps tangox_cpu_block_ops = {
    .read = tangox_cpu_block_read,
    .write = tangox_cpu_block_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* -------------------------------------------------------------------------
 * DSP DRAM Sink (0x00000000 - 0x03FFFFFF, 64 MB)
 * On physical SMP8643 silicon, CPU writes to DSP DRAM window are silently
 * dropped and reads return 0x00000000. Modeling this catches the stock 2.6.22
 * KSEG1ADDR(__pa(va)) 64 MB offset bug immediately!
 * ------------------------------------------------------------------------- */
static uint64_t tangox_dsp_sink_read(void *opaque, hwaddr addr, unsigned size)
{
    return 0;
}

static void tangox_dsp_sink_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    /* Drop CPU writes to DSP DRAM window, matching physical SMP8643 */
}

static const MemoryRegionOps tangox_dsp_sink_ops = {
    .read = tangox_dsp_sink_read,
    .write = tangox_dsp_sink_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8, .unaligned = true },
};

/* -------------------------------------------------------------------------
 * System Block (PLL0/1/2, Premux, Sysmux, CleanDivs, 27MHz XTAL, Watchdog)
 * ------------------------------------------------------------------------- */
typedef struct TangoxSysBlockState {
    MemoryRegion mmio;

    /* Clock Tree Registers (0x10000 - 0x100FF) */
    uint32_t clk_regs[0x40]; /* 0x00..0xFC */

    /* GPIO / IR stub registers */
    uint32_t gpio_regs[0x10];

    /* 27 MHz Hardware Watchdog (0x1FD00 / 0x1FD04) */
    uint32_t wd_counter;     /* Last loaded counter value */
    uint32_t wd_config;      /* Bit 31: disable, Bit 0: xtal_in source */
    int64_t  wd_load_ns;     /* Virtual clock timestamp when counter started */
    bool     wd_running;
    QEMUTimer *wd_timer;
} TangoxSysBlockState;

static void tangox_wdt_recalc(TangoxSysBlockState *s)
{
    bool disabled = (s->wd_config & (1U << 31)) != 0;

    if (disabled || s->wd_counter == 0) {
        s->wd_running = false;
        timer_del(s->wd_timer);
        return;
    }

    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    s->wd_load_ns = now;
    s->wd_running = true;

    if (s->wd_counter <= 1) {
        timer_mod(s->wd_timer, now + 1000); /* Immediate expiration (1 us) */
    } else {
        uint64_t delay_ns = muldiv64(s->wd_counter - 1,
                                     NANOSECONDS_PER_SECOND,
                                     TANGOX_XTAL_HZ);
        timer_mod(s->wd_timer, now + (int64_t)delay_ns);
    }
}

static uint32_t tangox_wdt_current_counter(const TangoxSysBlockState *s)
{
    if (!s->wd_running || (s->wd_config & (1U << 31))) {
        return s->wd_counter;
    }
    int64_t elapsed_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) - s->wd_load_ns;
    if (elapsed_ns <= 0) {
        return s->wd_counter;
    }
    uint64_t ticks = muldiv64((uint64_t)elapsed_ns,
                              TANGOX_XTAL_HZ,
                              NANOSECONDS_PER_SECOND);
    if (ticks >= s->wd_counter) {
        return 1;
    }
    return s->wd_counter - (uint32_t)ticks;
}

static void tangox_wdt_expired_cb(void *opaque)
{
    TangoxSysBlockState *s = opaque;
    s->wd_running = false;
    s->wd_counter = 0;
    qemu_log_mask(LOG_GUEST_ERROR,
                  "[TANGOX WDT] Hardware watchdog expired -> asserting warm reset!\n");
    qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
}

static void tangox_sys_block_reset_clocks(TangoxSysBlockState *s)
{
    memset(s->clk_regs, 0, sizeof(s->clk_regs));

    /*
     * Exact Sigma SMP8643 Yamon clock tree configuration (27 MHz XTAL):
     * - PLL0 (0x00, bias=2): mux=1 (xtal), M=0 (+2=2), N=96 (+2=98), K=0 -> 1323 MHz
     *   PLL0 div (0x04): d1=2 (661.5 MHz), d2=2 (661.5 MHz)
     * - PLL1 (0x08, bias=1): mux=1 (xtal), M=1 (+1=2), N=97 (+1=98), K=0 -> 1323 MHz
     *   PLL1 div (0x0c): d1=2 (661.5 MHz), d2=2 (661.5 MHz)
     * - PLL2 (0x10, bias=1): mux=1 (xtal), M=1 (+1=2), N=59 (+1=60), K=0 -> 810 MHz
     *   PLL2 div (0x14): d1=2 (405 MHz), d2=2 (405 MHz)
     * - clk_mux (0x30): sata_clk (bits 7:4 = 2 -> pll2_d2), usb_clk (bits 11:8 = 2 -> pll2_d1)
     * - premux (0x34): sys=1 (pll1_clk = 1323 MHz), cd=2 (pll1_clk = 1323 MHz)
     * - vo_mux (0x38): vo0=1, vo1=1
     * - sysmux (0x3c): mux=1 (premux), idx=1 -> sys_clk=/4 (330.75 MHz),
     *   cpu_clk=/2 (661.5 MHz), dsp_clk=/4 (330.75 MHz)
     */
    s->clk_regs[0x00 >> 2] = (1U << 24) | (0U << 16) | 96U;
    s->clk_regs[0x04 >> 2] = 0x00000202U;
    s->clk_regs[0x08 >> 2] = (1U << 24) | (1U << 16) | 97U;
    s->clk_regs[0x0c >> 2] = 0x00000202U;
    s->clk_regs[0x10 >> 2] = (1U << 24) | (1U << 16) | 59U;
    s->clk_regs[0x14 >> 2] = 0x00000202U;
    s->clk_regs[0x30 >> 2] = 0x00000220U;
    s->clk_regs[0x34 >> 2] = 0x00000201U;
    s->clk_regs[0x38 >> 2] = 0x00000011U;
    s->clk_regs[0x3c >> 2] = 0x00000101U;

    /* CleanDiv 0..10 (0x80..0xD4): enabled (ctrl=0), nominal fractional div=0 */
    for (unsigned off = 0x80; off <= 0xd4; off += 8) {
        s->clk_regs[off >> 2] = 0;
        s->clk_regs[(off + 4) >> 2] = 0;
    }
}

static uint64_t tangox_sys_block_read(void *opaque, hwaddr addr, unsigned size)
{
    TangoxSysBlockState *s = opaque;

    if (addr == 0x0048) {
        /* SYS_xtal_in_cnt: 27 MHz free-running crystal counter */
        return (uint32_t)muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                  TANGOX_XTAL_HZ,
                                  NANOSECONDS_PER_SECOND);
    }

    if (addr < 0x0100) {
        uint32_t word = s->clk_regs[(addr & ~3ULL) >> 2];
        unsigned shift = (addr & 3U) * 8;
        uint64_t mask = (size == 4) ? 0xffffffffULL : ((1ULL << (size * 8)) - 1);
        return (word >> shift) & mask;
    }

    if (addr >= 0x0500 && addr < 0x0540) {
        return s->gpio_regs[(addr - 0x0500) >> 2];
    }

    if (addr >= 0xfd00 && addr < 0xfd08) {
        uint32_t reg = (addr < 0xfd04) ? tangox_wdt_current_counter(s) : s->wd_config;
        unsigned shift = (addr & 3U) * 8;
        uint64_t mask = (size == 4) ? 0xffffffffULL : ((1ULL << (size * 8)) - 1);
        return (reg >> shift) & mask;
    }

    return 0;
}

static void tangox_sys_block_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    TangoxSysBlockState *s = opaque;

    if (addr < 0x0100 && addr != 0x0048) {
        uint32_t idx = (addr & ~3ULL) >> 2;
        unsigned shift = (addr & 3U) * 8;
        uint32_t mask = (size == 4) ? 0xffffffffU : (((1U << (size * 8)) - 1) << shift);
        s->clk_regs[idx] = (s->clk_regs[idx] & ~mask) | (((uint32_t)val << shift) & mask);
        return;
    }

    if (addr >= 0x0500 && addr < 0x0540) {
        s->gpio_regs[(addr - 0x0500) >> 2] = (uint32_t)val;
        return;
    }

    /*
     * Hardware Watchdog (0x1FD00 = WD_COUNTER, 0x1FD04..0x1FD07 = WD_CONFIG):
     * Supports both 32-bit writel() (tangox_wdt.c / devmem) AND 8-bit byte-enable
     * writeb(0x80, 0xFD07) / writeb(0x00, 0xFD07) used by tangox_machine_restart()!
     */
    if (addr >= 0xfd00 && addr < 0xfd04) {
        unsigned shift = (addr & 3U) * 8;
        uint32_t mask = (size == 4) ? 0xffffffffU : (((1U << (size * 8)) - 1) << shift);
        s->wd_counter = (s->wd_counter & ~mask) | (((uint32_t)val << shift) & mask);
        tangox_wdt_recalc(s);
        return;
    }

    if (addr >= 0xfd04 && addr < 0xfd08) {
        unsigned shift = (addr & 3U) * 8;
        uint32_t mask = (size == 4) ? 0xffffffffU : (((1U << (size * 8)) - 1) << shift);
        uint32_t old_cfg = s->wd_config;
        s->wd_config = (s->wd_config & ~mask) | (((uint32_t)val << shift) & mask);
        if ((old_cfg ^ s->wd_config) & (1U << 31)) {
            tangox_wdt_recalc(s);
        }
        return;
    }
}

static const MemoryRegionOps tangox_sys_block_ops = {
    .read = tangox_sys_block_read,
    .write = tangox_sys_block_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* -------------------------------------------------------------------------
 * Host Interface Block (0x00020000 - 0x0002FFFF)
 * Models:
 *  - Chip ID: SMP8643 ES3 (0x2fee8 = 0x8643, 0x2feec = 0x0003)
 *  - Tangox USB PHY registers (0x21700 - 0x217FF)
 *  - Synopsys DesignWare SATA0 (0x23000), SATA1 (0x23800), SATA PHY (0x2400c),
 *    and Tangox SBOX/DMA (0x290a0, 0x2b000) clean no-drive state
 * ------------------------------------------------------------------------- */
typedef struct TangoxHostBlockState {
    MemoryRegion mmio;
    uint32_t usb_phy_regs[0x40];
    uint32_t sata_phy_regs[4];
    uint32_t sata0_regs[0x200];
    uint32_t sata1_regs[0x200];
    uint32_t sbox_regs[0x100];
} TangoxHostBlockState;

static void tangox_host_block_reset(void *opaque)
{
    TangoxHostBlockState *s = opaque;
    memset(s->usb_phy_regs, 0, sizeof(s->usb_phy_regs));
    memset(s->sata_phy_regs, 0, sizeof(s->sata_phy_regs));
    memset(s->sata0_regs, 0, sizeof(s->sata0_regs));
    memset(s->sata1_regs, 0, sizeof(s->sata1_regs));
    memset(s->sbox_regs, 0, sizeof(s->sbox_regs));

    /* Synopsys DWC SATA version "1.82" ('1','8','2','*') at REG_OFFSET(0x64) + 0x90 = 0xF4 */
    s->sata0_regs[0x0f8 >> 2] = 0x3138322aU; /* versionr */
    s->sata0_regs[0x0fc >> 2] = 0x00000000U; /* idr */
    /* ATA Command/Status register (0x1c): DRDY (0x40), not BSY, no drive present */
    s->sata0_regs[0x01c >> 2] = 0x00000000U;

    s->sata1_regs[0x0f8 >> 2] = 0x3138322aU;
    s->sata1_regs[0x0fc >> 2] = 0x00000001U;
    s->sata1_regs[0x01c >> 2] = 0x00000000U;
}

static uint64_t tangox_host_block_read(void *opaque, hwaddr addr, unsigned size)
{
    TangoxHostBlockState *s = opaque;

    /* Tangox USB PHY (0x21700 - 0x217FF) */
    if (addr >= 0x1700 && addr < 0x1800) {
        return s->usb_phy_regs[(addr - 0x1700) >> 2];
    }

    /* SATA0 DWC (0x23000 - 0x237FF) */
    if (addr >= 0x3000 && addr < 0x3800) {
        return s->sata0_regs[(addr - 0x3000) >> 2];
    }

    /* SATA1 DWC (0x23800 - 0x23FFF) */
    if (addr >= 0x3800 && addr < 0x4000) {
        return s->sata1_regs[(addr - 0x3800) >> 2];
    }

    /* SATA PHY (0x2400c - 0x2401b) */
    if (addr >= 0x400c && addr < 0x401c) {
        return s->sata_phy_regs[(addr - 0x400c) >> 2];
    }

    /* Tangox DMA / SBOX (0x290a0..0x290af, 0x2b000..0x2b1ff) */
    if (addr >= 0xb000 && addr < 0xb400) {
        return s->sbox_regs[(addr - 0xb000) >> 2];
    }

    switch (addr) {
    case 0xfee8: /* Chip ID: Sigma Designs SMP8643 */
        return 0x8643;
    case 0xfeec: /* Chip Revision: ES3 (matches physical Popcorn Hour A-210) */
        return 0x0003;
    default:
        return 0;
    }
}

static void tangox_host_block_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    TangoxHostBlockState *s = opaque;
    uint32_t v32 = (uint32_t)val;

    if (addr >= 0x1700 && addr < 0x1800) {
        s->usb_phy_regs[(addr - 0x1700) >> 2] = v32;
        return;
    }

    if (addr >= 0x3000 && addr < 0x3800) {
        hwaddr off = addr - 0x3000;
        if (off == 0x0f8 || off == 0x0fc) {
            return; /* versionr / idr read-only */
        }
        if (off == 0x078) { /* intpr write-1-to-clear */
            s->sata0_regs[off >> 2] &= ~v32;
            return;
        }
        if (off == 0x028) { /* SCR_ERROR write-1-to-clear */
            s->sata0_regs[off >> 2] &= ~v32;
            return;
        }
        s->sata0_regs[off >> 2] = v32;
        return;
    }

    if (addr >= 0x3800 && addr < 0x4000) {
        hwaddr off = addr - 0x3800;
        if (off == 0x0f8 || off == 0x0fc) {
            return;
        }
        if (off == 0x078 || off == 0x028) {
            s->sata1_regs[off >> 2] &= ~v32;
            return;
        }
        s->sata1_regs[off >> 2] = v32;
        return;
    }

    if (addr >= 0x400c && addr < 0x401c) {
        s->sata_phy_regs[(addr - 0x400c) >> 2] = v32;
        return;
    }

    if (addr >= 0xb000 && addr < 0xb400) {
        s->sbox_regs[(addr - 0xb000) >> 2] = v32;
        return;
    }
}

static const MemoryRegionOps tangox_host_block_ops = {
    .read = tangox_host_block_read,
    .write = tangox_host_block_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* -------------------------------------------------------------------------
 * Flash Region (0x40000000 - 0x50000000, CS0-CS3 read-only response)
 * ------------------------------------------------------------------------- */
static uint64_t tangox_flash_read(void *opaque, hwaddr addr, unsigned size)
{
    return 0xffffffffffffffffULL;
}

static void tangox_flash_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
}

static const MemoryRegionOps tangox_flash_ops = {
    .read = tangox_flash_read,
    .write = tangox_flash_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4, .unaligned = true },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/* -------------------------------------------------------------------------
 * Tangox UART Adapter (Maps Tangox unrolled register offsets to standard 16550)
 * ------------------------------------------------------------------------- */
typedef struct TangoxUART {
    SerialState *serial;
    MemoryRegion mmio;
    uint32_t clkdiv;
    uint32_t clksel;
} TangoxUART;

static uint64_t tangox_uart_read(void *opaque, hwaddr addr, unsigned size)
{
    TangoxUART *u = opaque;
    SerialState *s = u->serial;
    hwaddr reg;

    switch (addr) {
    case 0x00: /* UART_RBR */
        reg = 0;
        break;
    case 0x08: /* UART_IER */
        reg = 1;
        break;
    case 0x0c: /* UART_IIR */
        reg = 2;
        break;
    case 0x14: /* UART_LCR */
        reg = 3;
        break;
    case 0x18: /* UART_MCR */
        reg = 4;
        break;
    case 0x1c: /* UART_LSR */
        reg = 5;
        break;
    case 0x20: /* UART_MSR */
        reg = 6;
        break;
    case 0x24: /* UART_SCR */
        reg = 7;
        break;
    case 0x28: /* UART_CLKDIV */
        return u->clkdiv;
    case 0x2c: /* UART_CLKSEL */
        return u->clksel;
    default:
        return 0;
    }
    return serial_io_ops.read(s, reg, 1);
}

static void tangox_uart_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    TangoxUART *u = opaque;
    SerialState *s = u->serial;
    hwaddr reg;

    switch (addr) {
    case 0x00:
    case 0x04: /* UART_THR */
        reg = 0;
        break;
    case 0x08: /* UART_IER */
        reg = 1;
        break;
    case 0x10: /* UART_FCR */
        reg = 2;
        break;
    case 0x14: /* UART_LCR */
        reg = 3;
        break;
    case 0x18: /* UART_MCR */
        reg = 4;
        break;
    case 0x24: /* UART_SCR */
        reg = 7;
        break;
    case 0x28: /* UART_CLKDIV */
        u->clkdiv = (uint32_t)val;
        return;
    case 0x2c: /* UART_CLKSEL */
        u->clksel = (uint32_t)val;
        return;
    default:
        return;
    }
    serial_io_ops.write(s, reg, val & 0xff, 1);
}

static const MemoryRegionOps tangox_uart_ops = {
    .read = tangox_uart_read,
    .write = tangox_uart_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
        .unaligned = true,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

/* -------------------------------------------------------------------------
 * Tangox NB8800 Gigabit Ethernet MAC + Vitesse VSC8601 RGMII PHY Model
 *  - Dynamic GBUS DMA translation via cpu_block->remap[2..7]
 *  - Asynchronous timer-driven TX DMA completion (2 us delay) so level IRQ 38
 *    fires outside nb8800_xmit(), exercising the exact NAPI + irq-tango masking
 *    concurrency path as physical SMP8643 silicon!
 * ------------------------------------------------------------------------- */
#define NB8800_BASE           0x00026000ULL
#define NB8800_SIZE           0x800

#define NB8800_MDIO_CMD       0x020
#define NB8800_MDIO_STS       0x024
#define NB8800_MC_INIT        0x02e
#define NB8800_SLEEP_MODE     0x07e
#define NB8800_WAKEUP         0x07f
#define NB8800_TXC_CR         0x100
#define NB8800_TXC_SR         0x104
#define NB8800_TX_DESC_ADDR   0x10c
#define NB8800_TX_ITR         0x118
#define NB8800_RXC_CR         0x200
#define NB8800_RXC_SR         0x204
#define NB8800_RX_DESC_ADDR   0x20c
#define NB8800_RX_ITR         0x218
#define NB8800_PAD_MODE       0x400
#define NB8800_TANGOX_RESET   0x424

#define TCR_EN                (1U << 0)
#define TSR_TI                (1U << 0)
#define TSR_DI                (1U << 2)

#define RCR_EN                (1U << 0)
#define RSR_RI                (1U << 0)
#define RSR_DI                (1U << 2)

#define DESC_ID               (1U << 23)
#define DESC_EOC              (1U << 22)
#define DESC_EOF              (1U << 21)

typedef struct TangoxNB8800State {
    MemoryRegion mmio;
    NICState *nic;
    NICConf conf;
    qemu_irq irq;
    TangoxCpuBlockState *cpu_block;
    QEMUTimer *tx_timer;

    uint32_t mdio_cmd;
    uint32_t mdio_sts;
    uint8_t phy_page;
    uint16_t phy_regs[32];
    uint16_t phy_ext_regs[32];

    uint32_t txc_cr;
    uint32_t txc_sr;
    uint32_t tx_desc_addr;
    uint32_t tx_itr;

    uint32_t rxc_cr;
    uint32_t rxc_sr;
    uint32_t rx_desc_addr;
    uint32_t rx_itr;

    uint8_t regs[NB8800_SIZE];
} TangoxNB8800State;

static inline hwaddr tangox_nb8800_dma_phys(const TangoxNB8800State *s, uint32_t addr)
{
    return tangox_gbus_to_phys(s->cpu_block, addr);
}

static void tangox_nb8800_update_irq(TangoxNB8800State *s)
{
    int level = ((s->txc_sr & 0x0f) != 0 || (s->rxc_sr & 0x0f) != 0) ? 1 : 0;
    qemu_set_irq(s->irq, level);
}

static void tangox_nb8800_reset(TangoxNB8800State *s)
{
    if (s->tx_timer) {
        timer_del(s->tx_timer);
    }
    memset(s->regs, 0, sizeof(s->regs));
    memset(s->phy_regs, 0, sizeof(s->phy_regs));
    memset(s->phy_ext_regs, 0, sizeof(s->phy_ext_regs));

    s->mdio_cmd = 0;
    s->mdio_sts = 0;
    s->phy_page = 0;
    s->txc_cr = 0;
    s->txc_sr = 0;
    s->tx_desc_addr = 0;
    s->tx_itr = 0;
    s->rxc_cr = 0;
    s->rxc_sr = 0;
    s->rx_desc_addr = 0;
    s->rx_itr = 0;

    /* Vitesse VSC8601 RGMII PHY default registers (1000BASE-T Full Duplex Link UP) */
    s->phy_regs[0] = 0x1140;    /* BMCR: 1000Mbps, ANeg enabled, Full Duplex */
    s->phy_regs[1] = 0x796d;    /* BMSR: Link UP, ANeg complete, ESTATUS */
    s->phy_regs[2] = 0x0007;    /* PHYSID1 */
    s->phy_regs[3] = 0x0421;    /* PHYSID2 (VSC8601) */
    s->phy_regs[4] = 0x01e1;    /* ADVERTISE */
    s->phy_regs[5] = 0xc5e1;    /* LPA */
    s->phy_regs[9] = 0x0e00;    /* CTRL1000 */
    s->phy_regs[10] = 0x3800;   /* STAT1000: LP 1000FD */
    s->phy_regs[15] = 0x3000;   /* ESTATUS */
    s->phy_regs[0x17] = 0x0100; /* MII_RESV1: RGMII skew compensation */
    s->phy_regs[0x1c] = 0xa036; /* AUX_CTL_STS: 1000Mbps FD */

    /* Yamon RGMII PAD_MODE upper nibble strap (0xa0) + TANGOX_RESET deasserted */
    s->regs[NB8800_PAD_MODE] = 0xa0;
    s->regs[NB8800_TANGOX_RESET] = 1;
    tangox_nb8800_update_irq(s);
}

static void tangox_nb8800_reset_cb(void *opaque)
{
    tangox_nb8800_reset((TangoxNB8800State *)opaque);
}

static void tangox_nb8800_mdio_cmd_write(TangoxNB8800State *s, uint32_t val)
{
    s->mdio_cmd = val;

    if (val & (1U << 31)) { /* MDIO_CMD_GO */
        uint32_t phy_id = (val >> 21) & 0x1f;
        uint32_t reg = (val >> 16) & 0x1f;
        bool is_write = (val & (1U << 26)) != 0; /* MDIO_CMD_WR */

        if (phy_id == 1) {
            if (is_write) {
                uint16_t data = val & 0xffff;
                if (reg == 31) {
                    s->phy_page = (uint8_t)(data & 0x01);
                } else if (s->phy_page == 1) {
                    s->phy_ext_regs[reg] = data;
                    /*
                     * Silicon Trap #9 Guard: Writing 0x004A to VSC8601 Extended
                     * Page 1 Reg 16 activates ActiPHY sleep mode and drops link!
                     */
                    if (reg == 16 && (data & 0x0040)) {
                        qemu_log_mask(LOG_GUEST_ERROR,
                                      "[TANGOX SILICON GUARD] VSC8601 ExtPage1 Reg16=0x%04x "
                                      "activated ActiPHY sleep -> dropping link!\n", data);
                        s->phy_regs[1] &= ~0x0004; /* Drop BMSR_LSTATUS */
                    }
                } else {
                    s->phy_regs[reg] = data;
                    if (reg == 0) {
                        s->phy_regs[0] &= ~0x8000; /* Auto-clear BMCR_RESET */
                    }
                    if (!(s->phy_ext_regs[16] & 0x0040)) {
                        s->phy_regs[1] = 0x796d;
                    }
                    s->phy_regs[2] = 0x0007;
                    s->phy_regs[3] = 0x0421;
                    s->phy_regs[10] = 0x3800;
                    s->phy_regs[15] = 0x3000;
                }
                s->mdio_sts = 0;
            } else {
                if (reg == 31) {
                    s->mdio_sts = s->phy_page;
                } else if (s->phy_page == 1) {
                    s->mdio_sts = s->phy_ext_regs[reg];
                } else {
                    s->mdio_sts = s->phy_regs[reg];
                }
            }
        } else {
            s->mdio_sts = 0x80000000U; /* MDIO_STS_ERR */
        }

        s->mdio_cmd &= ~(1U << 31);
    }
}

static void tangox_nb8800_tx_Timer_cb(void *opaque)
{
    TangoxNB8800State *s = opaque;
    uint32_t cur = s->tx_desc_addr;
    uint8_t pkt[4096];
    uint32_t pkt_len = 0;
    int limit = 512;
    bool sent_any = false;

    while ((s->txc_cr & TCR_EN) && cur && limit-- > 0) {
        struct {
            uint32_t s_addr;
            uint32_t n_addr;
            uint32_t r_addr;
            uint32_t config;
        } desc;

        cpu_physical_memory_read(tangox_nb8800_dma_phys(s, cur), &desc, sizeof(desc));
        desc.s_addr = le32_to_cpu(desc.s_addr);
        desc.n_addr = le32_to_cpu(desc.n_addr);
        desc.r_addr = le32_to_cpu(desc.r_addr);
        desc.config = le32_to_cpu(desc.config);

        uint32_t len = desc.config & 0xffff;
        if (len > 0 && desc.s_addr && (pkt_len + len <= sizeof(pkt))) {
            cpu_physical_memory_read(tangox_nb8800_dma_phys(s, desc.s_addr),
                                     pkt + pkt_len, len);
            pkt_len += len;
        }

        if ((desc.config & DESC_EOF) || (desc.config & DESC_EOC)) {
            if (pkt_len > 0) {
                if (s->nic) {
                    qemu_send_packet(qemu_get_queue(s->nic), pkt, pkt_len);
                }
                if (desc.r_addr) {
                    uint32_t report = cpu_to_le32(pkt_len << 16);
                    cpu_physical_memory_write(tangox_nb8800_dma_phys(s, desc.r_addr),
                                              &report, sizeof(report));
                }
                pkt_len = 0;
                sent_any = true;
            }
        }

        cur = desc.n_addr;
        if (desc.config & DESC_EOC) {
            s->txc_cr &= ~TCR_EN;
            break;
        }
    }

    s->tx_desc_addr = cur;
    if (sent_any) {
        s->txc_sr |= (TSR_DI | TSR_TI);
        tangox_nb8800_update_irq(s);
    }
}

static bool tangox_nb8800_can_receive(NetClientState *nc)
{
    TangoxNB8800State *s = qemu_get_nic_opaque(nc);
    return (s->rxc_cr & RCR_EN) && (s->rx_desc_addr != 0);
}

static ssize_t tangox_nb8800_receive(NetClientState *nc, const uint8_t *buf, size_t size)
{
    TangoxNB8800State *s = qemu_get_nic_opaque(nc);

    if (!(s->rxc_cr & RCR_EN) || !s->rx_desc_addr) {
        return 0;
    }

    struct {
        uint32_t s_addr;
        uint32_t n_addr;
        uint32_t r_addr;
        uint32_t config;
    } desc;

    cpu_physical_memory_read(tangox_nb8800_dma_phys(s, s->rx_desc_addr),
                             &desc, sizeof(desc));
    desc.s_addr = le32_to_cpu(desc.s_addr);
    desc.n_addr = le32_to_cpu(desc.n_addr);
    desc.r_addr = le32_to_cpu(desc.r_addr);
    desc.config = le32_to_cpu(desc.config);

    if (!desc.s_addr || !desc.r_addr) {
        return 0;
    }

    /* Ethernet minimum frame padding (60 bytes payload before FCS) */
    uint8_t padded[64];
    const uint8_t *src = buf;
    size_t len = size;
    if (len < 60) {
        memset(padded, 0, sizeof(padded));
        memcpy(padded, buf, len);
        src = padded;
        len = 60;
    } else if (len > 1534) {
        len = 1534;
    }

    cpu_physical_memory_write(tangox_nb8800_dma_phys(s, desc.s_addr), src, len);
    uint32_t report = cpu_to_le32((uint32_t)len << 16);
    cpu_physical_memory_write(tangox_nb8800_dma_phys(s, desc.r_addr), &report, sizeof(report));

    if (desc.config & DESC_EOC) {
        s->rxc_cr &= ~RCR_EN;
    }

    s->rx_desc_addr = desc.n_addr;
    s->rxc_sr |= (RSR_RI | RSR_DI);
    tangox_nb8800_update_irq(s);

    return size;
}

static void tangox_nb8800_cleanup(NetClientState *nc)
{
    TangoxNB8800State *s = qemu_get_nic_opaque(nc);
    s->nic = NULL;
}

static NetClientInfo net_tangox_nb8800_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = tangox_nb8800_can_receive,
    .receive = tangox_nb8800_receive,
    .cleanup = tangox_nb8800_cleanup,
};

static uint64_t tangox_nb8800_read(void *opaque, hwaddr addr, unsigned size)
{
    TangoxNB8800State *s = opaque;

    switch (addr) {
    case NB8800_MDIO_CMD:
        return s->mdio_cmd;
    case NB8800_MDIO_STS:
        return s->mdio_sts;
    case NB8800_MC_INIT:
    case NB8800_WAKEUP:
        return 0; /* Self-clearing command bits */
    case NB8800_TXC_CR:
        return s->txc_cr;
    case NB8800_TXC_SR:
        return s->txc_sr;
    case NB8800_TX_DESC_ADDR:
        return s->tx_desc_addr;
    case NB8800_TX_ITR:
        return s->tx_itr;
    case NB8800_RXC_CR:
        return s->rxc_cr;
    case NB8800_RXC_SR:
        return s->rxc_sr;
    case NB8800_RX_DESC_ADDR:
        return s->rx_desc_addr;
    case NB8800_RX_ITR:
        return s->rx_itr;
    default:
        break;
    }

    if (addr + size <= sizeof(s->regs)) {
        uint64_t val = 0;
        for (unsigned i = 0; i < size; i++) {
            val |= (uint64_t)s->regs[addr + i] << (8 * i);
        }
        return val;
    }
    return 0;
}

static void tangox_nb8800_write(void *opaque, hwaddr addr, uint64_t val, unsigned size)
{
    TangoxNB8800State *s = opaque;
    uint32_t v32 = (uint32_t)val;

    switch (addr) {
    case NB8800_MDIO_CMD:
        tangox_nb8800_mdio_cmd_write(s, v32);
        return;
    case NB8800_MDIO_STS:
        s->mdio_sts = v32;
        return;
    case NB8800_MC_INIT:
    case NB8800_WAKEUP:
        s->regs[addr] = 0;
        return;
    case NB8800_TXC_CR:
        s->txc_cr = v32;
        if (s->txc_cr & TCR_EN) {
            /* Schedule asynchronous TX DMA completion after 2 us */
            timer_mod(s->tx_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 2000);
        }
        return;
    case NB8800_TXC_SR:
        s->txc_sr &= ~v32;
        tangox_nb8800_update_irq(s);
        return;
    case NB8800_TX_DESC_ADDR:
        s->tx_desc_addr = v32;
        return;
    case NB8800_TX_ITR:
        s->tx_itr = v32;
        return;
    case NB8800_RXC_CR:
        s->rxc_cr = v32;
        if ((s->rxc_cr & RCR_EN) && s->rx_desc_addr && s->nic) {
            qemu_flush_queued_packets(qemu_get_queue(s->nic));
        }
        return;
    case NB8800_RXC_SR:
        s->rxc_sr &= ~v32;
        tangox_nb8800_update_irq(s);
        return;
    case NB8800_RX_DESC_ADDR:
        s->rx_desc_addr = v32;
        if ((s->rxc_cr & RCR_EN) && s->rx_desc_addr && s->nic) {
            qemu_flush_queued_packets(qemu_get_queue(s->nic));
        }
        return;
    case NB8800_RX_ITR:
        s->rx_itr = v32;
        return;
    default:
        break;
    }

    if (addr + size <= sizeof(s->regs)) {
        for (unsigned i = 0; i < size; i++) {
            s->regs[addr + i] = (uint8_t)(val >> (8 * i));
        }
    }
}

static const MemoryRegionOps tangox_nb8800_ops = {
    .read = tangox_nb8800_read,
    .write = tangox_nb8800_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 1,
        .max_access_size = 4,
        .unaligned = true,
    },
    .impl = {
        .min_access_size = 1,
        .max_access_size = 4,
    },
};

/* -------------------------------------------------------------------------
 * Bootloader Handoff, CPU Silicon Configuration & Warm-Reset Guards
 * ------------------------------------------------------------------------- */
static void tangox_cpu_reset(void *opaque)
{
    TangoxResetData *s = opaque;
    CPUMIPSState *env = &s->cpu->env;
    TangoxCpuBlockState *cb = s->cpu_block;

    cpu_reset(CPU(s->cpu));

    /*
     * Configure exact Popcorn Hour A-210 MIPS 74Kf silicon identity:
     *  - PRid = 0x00019749 (MIPS 74Kf rev 49)
     *  - CP0_Config7.WII = 1 (Wait IE Ignore, required by Linux r4k_wait_irqoff)
     *  - 32 KB 4-way VIPT I-cache & D-cache, 32-byte line size:
     *    IS=2 (256 sets), IL=4 (32B), IA=3 (4-way)
     *    DS=2 (256 sets), DL=4 (32B), DA=3 (4-way)
     */
    env->CP0_PRid = 0x00019749;
    env->CP0_Config7 |= (1U << CP0C7_WII);
    env->CP0_Config1 &= ~((7U << CP0C1_IS) | (7U << CP0C1_IL) | (7U << CP0C1_IA) |
                          (7U << CP0C1_DS) | (7U << CP0C1_DL) | (7U << CP0C1_DA));
    env->CP0_Config1 |= (2U << CP0C1_IS) | (4U << CP0C1_IL) | (3U << CP0C1_IA) |
                        (2U << CP0C1_DS) | (4U << CP0C1_DL) | (3U << CP0C1_DA);

    if (s->warm_boot && cb) {
        /*
         * Silicon Warm-Reset Guards (Traps #8 & LR_CPU_BOOTSEL):
         * On physical SMP8643, warm reset preserves CPU_remap[0..7] and 8 KB LRAM.
         * 1. If CPU_remap[0] != 0x1fc00000, MIPS reset vector 0xbfc00000 misses ROM -> brick!
         * 2. If LRAM[0x1950] (LR_CPU_BOOTSEL) == 0, XPU halts Yamon boot -> brick!
         */
        uint32_t bootsel = ldl_le_p(&cb->lram[0x1950]);
        if (cb->remap[0] != 0x1fc00000U) {
            error_report("[TANGOX SILICON GUARD] Warm reset half-brick! "
                         "CPU_remap[0]=0x%08x (expected 0x1fc00000)", cb->remap[0]);
        }
        if (bootsel == 0) {
            error_report("[TANGOX SILICON GUARD] Warm reset boot halt! "
                         "LR_CPU_BOOTSEL (0x00061950) was clobbered to 0!");
        }

        /* Reset INTC mask/soft state on warm reset while preserving LRAM & remap[] */
        cb->irq_enable_lo = 0;
        cb->irq_enable_hi = 0;
        cb->irq_soft_lo = 0;
        cb->irq_soft_hi = 0;
        cb->edge_raw_lo = 0;
        cb->edge_raw_hi = 0;
        tangox_cpu_block_update_irq(cb);
    }
    s->warm_boot = true;

    env->active_tc.PC = s->entry;

    /*
     * Stage YAMON bootloader argv table in low On-Chip LRAM (0xA0060100, below
     * LR_STACKTOP 0x0900) so System DDR2 RAM (0x04000000 - 0x0FFFFFFF) remains
     * 100% contiguous with zero holes or overwritten pages!
     */
    if (cb) {
        uint32_t argv0_kva = TANGOX_BOOT_ARGV_KVA + 0x20;
        uint32_t argv1_kva = TANGOX_BOOT_ARGV_KVA + 0x30;
        stl_le_p(&cb->lram[TANGOX_BOOT_ARGV_OFF + 0], argv0_kva);
        stl_le_p(&cb->lram[TANGOX_BOOT_ARGV_OFF + 4], argv1_kva);
        stl_le_p(&cb->lram[TANGOX_BOOT_ARGV_OFF + 8], 0);

        memcpy(&cb->lram[TANGOX_BOOT_ARGV_OFF + 0x20], "vmlinux", 8);

        const char *cmd = (s->cmdline && strlen(s->cmdline)) ?
                          s->cmdline :
                          "console=ttyS0,115200 earlycon lpj=1650688 init=/init";
        size_t max_cmd = 0x0700;
        size_t cmd_len = strlen(cmd);
        if (cmd_len >= max_cmd) {
            cmd_len = max_cmd - 1;
        }
        memcpy(&cb->lram[TANGOX_BOOT_ARGV_OFF + 0x30], cmd, cmd_len);
        cb->lram[TANGOX_BOOT_ARGV_OFF + 0x30 + cmd_len] = '\0';

        env->active_tc.gpr[4] = 2;                     /* $a0 = argc */
        env->active_tc.gpr[5] = (int32_t)TANGOX_BOOT_ARGV_KVA; /* $a1 = argv */
        env->active_tc.gpr[6] = 0;                     /* $a2 = envp */
    }
}

static void tangox_init(MachineState *machine)
{
    const char *kernel_filename = machine->kernel_filename;
    const char *kernel_cmdline = machine->kernel_cmdline;
    MemoryRegion *address_space_mem = get_system_memory();
    Clock *cpuclk;
    MIPSCPU *cpu;
    CPUMIPSState *env;
    TangoxResetData *reset_data;
    uint64_t entry = 0x84000400ULL;

    cpuclk = clock_new(OBJECT(machine), "cpu-refclk");
    clock_set_hz(cpuclk, TANGOX_CPU_HZ);

    cpu = mips_cpu_create_with_clock(machine->cpu_type, cpuclk);
    env = &cpu->env;

    cpu_mips_irq_init_cpu(cpu);
    cpu_mips_clock_init(cpu);

    /* 1. 192 MB System DDR2 DRAM at physical 0x04000000 - 0x0FFFFFFF */
    memory_region_add_subregion(address_space_mem, TANGOX_RAM_BASE, machine->ram);

    /*
     * 2. GBUS Crossbar DMA Alias at 0x80000000 - 0x8BFFFFFF -> System DDR2 DRAM.
     * Allows standard QEMU SysBus DMA masters (EHCI / OHCI USB controllers) to
     * transparently access DDR2 buffers mapped via CONFIG_TANGOX_REMAP=y!
     */
    MemoryRegion *gbus_ram_alias = g_new(MemoryRegion, 1);
    memory_region_init_alias(gbus_ram_alias, OBJECT(machine), "tangox.gbus_ram",
                             machine->ram, 0, machine->ram_size);
    memory_region_add_subregion(address_space_mem, 0x80000000ULL, gbus_ram_alias);

    /* 3. 64 MB DSP DRAM Sink at physical 0x00000000 (priority -2 under MMIO) */
    MemoryRegion *dsp_sink = g_new(MemoryRegion, 1);
    memory_region_init_io(dsp_sink, OBJECT(machine), &tangox_dsp_sink_ops,
                          NULL, "tangox.dsp_window", TANGOX_DSP_SIZE);
    memory_region_add_subregion_overlap(address_space_mem, TANGOX_DSP_BASE,
                                        dsp_sink, -2);

    /* 4. CPU Block (0x00060000: 8 KB persistent LRAM + Timer0/1 + INTC + Remap) */
    TangoxCpuBlockState *cpu_block = g_new0(TangoxCpuBlockState, 1);
    cpu_block->timer0 = timer_new_ns(QEMU_CLOCK_VIRTUAL, tangox_timer0_cb, cpu_block);
    cpu_block->parent_irq = env->irq[2]; /* MIPS HW IRQ0 (IP2) */

    /* Cold power-on Yamon state: LR_CPU_BOOTSEL = 1 and factory GBUS remap[] */
    stl_le_p(&cpu_block->lram[0x1950], 1);
    stl_le_p(&cpu_block->lram[0x1f7c], TANGOX_SYS_HZ); /* LR_XOS_F_SYS_HZ */
    cpu_block->remap[0] = 0x1fc00000U;
    cpu_block->remap[1] = 0x00000000U;
    cpu_block->remap[2] = 0x80000000U;
    cpu_block->remap[3] = 0x84000000U;
    cpu_block->remap[4] = 0x88000000U;
    cpu_block->remap[5] = 0x10000000U;
    cpu_block->remap[6] = 0x00000000U;
    cpu_block->remap[7] = 0xcc000000U;

    memory_region_init_io(&cpu_block->mmio, OBJECT(machine), &tangox_cpu_block_ops,
                          cpu_block, "tangox.cpu_block", CPU_BLOCK_SIZE);
    memory_region_add_subregion_overlap(address_space_mem, CPU_BLOCK_BASE,
                                        &cpu_block->mmio, -1);

    /* 5. System Block (0x00010000: PLLs, CleanDivs, 27 MHz XTAL, Hardware WDT) */
    TangoxSysBlockState *sys_block = g_new0(TangoxSysBlockState, 1);
    sys_block->wd_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tangox_wdt_expired_cb, sys_block);
    sys_block->wd_config = (1U << 31) | 1U; /* Disabled at cold boot */
    tangox_sys_block_reset_clocks(sys_block);
    memory_region_init_io(&sys_block->mmio, OBJECT(machine), &tangox_sys_block_ops,
                          sys_block, "tangox.sys_block", SYS_BLOCK_SIZE);
    memory_region_add_subregion(address_space_mem, SYS_BLOCK_BASE, &sys_block->mmio);

    /* 6. Host Interface Block (0x00020000: SMP8643 ES3 ID, USB PHY, SATA DWC) */
    TangoxHostBlockState *host_block = g_new0(TangoxHostBlockState, 1);
    tangox_host_block_reset(host_block);
    qemu_register_reset(tangox_host_block_reset, host_block);
    memory_region_init_io(&host_block->mmio, OBJECT(machine), &tangox_host_block_ops,
                          host_block, "tangox.host_block", HOST_BLOCK_SIZE);
    memory_region_add_subregion(address_space_mem, HOST_BLOCK_BASE, &host_block->mmio);

    /* 7. Integrated USB 2.0 EHCI (0x00021400, 0x100, IRQ 40) & USB 1.1 OHCI (0x00021500, 0x100, IRQ 39)
     * Use 0x100-byte aliases so EHCI's default 4 KB MMIO region never shadows OHCI (0x21500) or USB PHY (0x21700)! */
    DeviceState *ehci_dev = qdev_new(TYPE_TANGOX_EHCI);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(ehci_dev), &error_fatal);
    MemoryRegion *ehci_alias = g_new(MemoryRegion, 1);
    memory_region_init_alias(ehci_alias, OBJECT(machine), "tangox.ehci_alias",
                             sysbus_mmio_get_region(SYS_BUS_DEVICE(ehci_dev), 0), 0, 0x100);
    memory_region_add_subregion_overlap(address_space_mem, TANGOX_EHCI_BASE, ehci_alias, 1);
    sysbus_connect_irq(SYS_BUS_DEVICE(ehci_dev), 0,
                       qemu_allocate_irq(tangox_intc_set_irq, cpu_block, 40));

    DeviceState *ohci_dev = qdev_new(TYPE_SYSBUS_OHCI);
    qdev_prop_set_uint32(ohci_dev, "num-ports", 2);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(ohci_dev), &error_fatal);
    MemoryRegion *ohci_alias = g_new(MemoryRegion, 1);
    memory_region_init_alias(ohci_alias, OBJECT(machine), "tangox.ohci_alias",
                             sysbus_mmio_get_region(SYS_BUS_DEVICE(ohci_dev), 0), 0, 0x100);
    memory_region_add_subregion_overlap(address_space_mem, TANGOX_OHCI_BASE, ohci_alias, 1);
    sysbus_connect_irq(SYS_BUS_DEVICE(ohci_dev), 0,
                       qemu_allocate_irq(tangox_intc_set_irq, cpu_block, 39));

    /* 8. CS0-CS3 Flash Region (0x40000000 - 0x4FFFFFFF) & Boot Vector Alias */
    MemoryRegion *flash_mr = g_new(MemoryRegion, 1);
    memory_region_init_io(flash_mr, OBJECT(machine), &tangox_flash_ops,
                          NULL, "tangox.flash", 256 * MiB);
    memory_region_add_subregion(address_space_mem, 0x40000000ULL, flash_mr);

    /* 9. Primary UART0 at 0x0006C100 (IRQ 1 on INTC irq0) */
    if (serial_hd(0)) {
        qemu_irq uart_irq = qemu_allocate_irq(tangox_intc_set_irq, cpu_block, 1);
        DeviceState *dev = qdev_new(TYPE_SERIAL);
        SerialState *s = SERIAL(dev);
        s->irq = uart_irq;
        qdev_prop_set_chr(dev, "chardev", serial_hd(0));
        qdev_prop_set_uint32(dev, "baudbase", 460800);
        qdev_realize_and_unref(dev, NULL, &error_fatal);

        TangoxUART *tuart = g_new0(TangoxUART, 1);
        tuart->serial = s;
        tuart->clksel = 1;
        memory_region_init_io(&tuart->mmio, OBJECT(machine), &tangox_uart_ops,
                              tuart, "tangox.uart0", 0x100);
        memory_region_add_subregion_overlap(address_space_mem, UART0_BASE,
                                            &tuart->mmio, 1);
    }

    /* 10. Aurora NB8800 Gigabit Ethernet MAC (0x00026000, IRQ 38) */
    TangoxNB8800State *nb8800 = g_new0(TangoxNB8800State, 1);
    nb8800->cpu_block = cpu_block;
    nb8800->irq = qemu_allocate_irq(tangox_intc_set_irq, cpu_block, 38);
    nb8800->tx_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, tangox_nb8800_tx_Timer_cb, nb8800);
    tangox_nb8800_reset(nb8800);
    qemu_register_reset(tangox_nb8800_reset_cb, nb8800);
    memory_region_init_io(&nb8800->mmio, OBJECT(machine), &tangox_nb8800_ops,
                          nb8800, "tangox.nb8800", NB8800_SIZE);
    memory_region_add_subregion_overlap(address_space_mem, NB8800_BASE,
                                        &nb8800->mmio, 1);

    if (nd_table[0].used) {
        qemu_check_nic_model(&nd_table[0], "nb8800");
        nb8800->conf.macaddr = nd_table[0].macaddr;
        nb8800->conf.peers.ncs[0] = nd_table[0].netdev;
        nb8800->conf.peers.queues = 1;
        nd_table[0].instantiated = 1;
        nb8800->nic = qemu_new_nic(&net_tangox_nb8800_info, &nb8800->conf,
                                   "nb8800", nd_table[0].model, NULL, nb8800);
        qemu_format_nic_info_str(qemu_get_queue(nb8800->nic), nb8800->conf.macaddr.a);
    }

    /* 11. Kernel Loading (ELF or flat raw Option B vmlinux.bin / Option A vmlinuz.bin) */
    if (kernel_filename) {
        uint64_t kernel_high;
        long kernel_size;

        kernel_size = load_elf(kernel_filename, NULL,
                               cpu_mips_kseg0_to_phys, NULL,
                               &entry, NULL,
                               &kernel_high, NULL, TARGET_BIG_ENDIAN,
                               EM_MIPS, 1, 0);

        if (kernel_size < 0) {
            uint64_t load_addr = TANGOX_RAM_BASE;
            entry = 0x84000400ULL;
            if (strstr(kernel_filename, "vmlinuz") || strstr(kernel_filename, "zImage")) {
                load_addr = 0x04800000ULL;
                entry = 0x84800000ULL;
            }
            kernel_size = load_image_targphys(kernel_filename, load_addr,
                                              machine->ram_size - (load_addr - TANGOX_RAM_BASE));
            if (kernel_size < 0) {
                error_report("tangox: could not load kernel '%s'", kernel_filename);
                exit(1);
            }
            /* Note: rom_add_blob_fixed inside load_image_targphys automatically
             * reloads raw binary payloads into DRAM across warm resets! */
            printf("[TANGOX QEMU] Loaded raw binary '%s' (%ld bytes) at 0x%08llx, Entry=0x%08llx\n",
                   kernel_filename, kernel_size,
                   (unsigned long long)load_addr, (unsigned long long)entry);
        }
    }

    reset_data = g_new0(TangoxResetData, 1);
    reset_data->cpu = cpu;
    reset_data->cpu_block = cpu_block;
    reset_data->entry = entry;
    reset_data->cmdline = kernel_cmdline;
    reset_data->warm_boot = false;
    qemu_register_reset(tangox_cpu_reset, reset_data);
}

static void tangox_machine_init(MachineClass *mc)
{
    mc->desc = "Popcorn Hour A-210 (Sigma Designs SMP8643 ES3)";
    mc->init = tangox_init;
    mc->default_cpu_type = MIPS_CPU_TYPE_NAME("74Kf");
    mc->default_ram_id = "tangox.ram";
    mc->default_ram_size = TANGOX_DEFAULT_RAM;
}

DEFINE_MACHINE("tangox", tangox_machine_init)
