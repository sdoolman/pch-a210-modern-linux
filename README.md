# 🍿 Popcorn Hour A-210 Modern Linux 4.9 LTS Bringup (`pch-a210-modern-linux`)

> Run **Modern Linux 4.9.0 LTS** on your **Popcorn Hour A-210 (Sigma Designs SMP8643)** via in-RAM injection.  
> **100% Non-Destructive • Zero Flash Writes • Autonomous Clean Warm Reboot • Interactive Root Shell in 7 Seconds.**

[![Kernel CI](https://github.com/sdoolman/linux-tangox/actions/workflows/kernel-ci.yml/badge.svg)](https://github.com/sdoolman/linux-tangox/actions/workflows/kernel-ci.yml)
[![Toolkit CI](https://github.com/sdoolman/pch-a210-modern-linux/actions/workflows/build.yml/badge.svg)](https://github.com/sdoolman/pch-a210-modern-linux/actions/workflows/build.yml)
[![Musl Station CI](https://github.com/sdoolman/pch-a210-modern-linux/actions/workflows/build-musl-station.yml/badge.svg)](https://github.com/sdoolman/pch-a210-modern-linux/actions/workflows/build-musl-station.yml)
[![Release](https://img.shields.io/github/v/release/sdoolman/pch-a210-modern-linux?label=Release&color=brightgreen)](https://github.com/sdoolman/pch-a210-modern-linux/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

---

## 🌟 Why this project?

The **Popcorn Hour A-210** (and its siblings A-200, C-200, C-300) is powered by the **Sigma Designs SMP8643** SoC—a capable **MIPS 74Kf core @ 661.5 MHz** with 192 MB of DDR2 system RAM and hardware media acceleration.

However, these units have remained stranded in time on ancient **Linux 2.6.22 (from 2007)**:
* 🚫 **No modern networking:** Missing modern crypto, IPv6, modern socket options, and contemporary network stacks.
* 🔒 **Ancient userspace:** Limited by obsolete libc libraries, making modern software incompatible.
* ⚠️ **High risk of bricking:** Attempting to flash experimental kernels to on-board NAND flash risks permanently soft-bricking the device.

**`pch-a210-modern-linux` bridges 17 years of Linux kernel history:**
It bootstraps **modern Linux 4.9.0 LTS entirely in DDR2 DRAM** using a custom loadable kernel module trampoline (`kjump.ko`), leaving your factory flash, Yamon bootloader, and Syabas firmware **completely untouched**.

```text
~ # uname -a
Linux (none) 4.9.0-pch-a210 mips GNU/Linux

~ # free -m
              total        used        free      shared  buff/cache   available
Mem:            185           6         171           5           7         170
Swap:            64           0          64

~ # df -h /share
Filesystem                Size      Used Available Use% Mounted on
/dev/sda3                26.5G      1.5G     25.0G   6% /share

~ # ifconfig eth0
eth0      Link encap:Ethernet  HWaddr 00:06:DC:81:4F:A3
          inet addr:192.168.1.4  Bcast:192.168.1.255  Mask:255.255.255.0
          UP BROADCAST RUNNING MULTICAST  MTU:1500  Metric:1
          RX packets:28 errors:0 dropped:0 overruns:0 frame:0
          TX packets:29 errors:0 dropped:0 overruns:0 carrier:0
```

---

## 🍓 Turning your Popcorn Hour into a Micro Utility Station

Instead of just an obsolete video player, you can repurpose the SMP8643 as an always-on, low-power Linux server (like a Raspberry Pi):

| Feature | Description | Status |
| :--- | :--- | :--- |
| **📱 Web Remote & Zero-USB Boot** | Hosted Web Controller at **[sdoolman.github.io/pch-toolkit](https://sdoolman.github.io/pch-toolkit/)** with live OS indicator, Wake/Standby/Deep Off, and **Zero-USB Pure Browser Relay** (uploads `kjump.ko` + `vmlinux.bin` straight from your browser to A-210 RAM in <1s). | **Supported** 🟢 |
| **🔑 Modern SSH (Port 22)** | **Dropbear SSH server** baked directly into both `initramfs` and `pch_station.img`. Supports key authentication and root shell access on port 22 immediately upon boot. | **Supported** 🟢 |
| **🐚 True Userspace & Rescue Shell** | Telnet daemons on ports 23 & 2323, netcat reverse shell, and fail-safe fallback to standalone rescue initramfs if storage is unmounted. | **Supported** 🟢 |
| **🔄 2-Stage Loopback SwitchRoot** | Early initramfs detects USB block devices, brings up networking, activates swap, loop-mounts `pch_station.img`, and pivots cleanly via `switch_root /mnt/station /init`. | **Supported** 🟢 |
| **💾 64 MB Swap Paging** | Automatic swap activation (`/share/swap.img`) completely solves memory pressure on the 192 MB DDR2 hardware. | **Supported** 🟢 |
| **🖥️ Virtual QEMU TangoX Board** | Emulate Sigma SMP8643 SoC (`-M tangox`) with full GBUS crossbar DMA translation, NB8800 Ethernet MAC, and VSC8601 PHY page banking. | **Supported** 🟢 |
| **💾 Internal SATA Storage** | Native **SMP8643 Synopsys DWC SATA + SATA PHY + SCSI disk drivers**, auto-mounting internal 3.5" or 2.5" SATA hard drives and SSDs to `/mnt/sata`. | **Supported** 🟢 |
| **💿 Zero-Format Loopback Storage** | **Android-style loopback ext4 image (`pch_station.img`)**. Copy one file to any FAT32 or NTFS USB drive—no repartitioning or formatting needed! | **Supported** 🟢 |

### 💾 Zero-Format Storage & 64 MB Swap: Use ANY USB Flash Drive
You do not need to format your USB drive to Linux `ext3` or `ext4`!
1. Plug your standard FAT32, NTFS, or ext3 USB drive into your PC.
2. Generate a 32 MB station image and 64 MB swap image:
   ```bash
   python scripts/make_station_image.py --station --station-size 32 --swap --swap-size 64
   ```
3. Copy `pch_station.img` and `swap.img` to your USB drive root.
4. Plug it into the Popcorn Hour. On boot, `/init` automatically mounts the USB drive, turns on swap (`swapon /share/swap.img`), mounts `pch_station.img` via loopback, and transitions to your persistent station rootfs!

---

## 🚀 Quickstart: Boot Modern Linux in 3 Minutes

You do not need to open the case, solder serial headers, or touch NAND flash.

### Prerequisites
* Popcorn Hour A-210 connected to your home LAN (e.g. `192.168.1.4`).
* A USB flash drive formatted as FAT32 or EXT3 plugged into the Popcorn Hour (mounted at `/share`).
* A host PC running Python 3.8+ on the same network.

---

### Option 0: 1-Click Zero-USB Web Remote (Fastest — No USB Drive Needed!)

Open the hosted Web Remote on any phone or PC browser on your LAN:
👉 **[https://sdoolman.github.io/pch-toolkit/](https://sdoolman.github.io/pch-toolkit/)**

1. Enter your Popcorn Hour IP (e.g. `192.168.1.4`). The live OS pill automatically detects **Stock OS**, **Linux 4.9**, or **Offline** and enables only relevant controls.
2. Click **Boot Linux 4.9** — the browser fetches `kjump.ko` + `vmlinux.bin` from GitHub Pages, relays them straight into `/tmp/netboot` RAM via a 2.6 KB receiver (`<1s`), verifies Gate 2 (`Status: LOADED`), and boots Linux 4.9 in ~15 seconds.
3. Click **Stock OS** anytime to cleanly warm-reboot back to factory Syabas OS via the scoped `:8080/cgi-bin/ctl` endpoint, or use **Wake / Standby / Deep Off** to conserve power.

---

### Option 1: 1-Click Automated CLI Boot (USB Drive)

Clone the repository and run the automated boot orchestrator:

```bash
git clone https://github.com/sdoolman/pch-a210-modern-linux.git
cd pch-a210-modern-linux

# Copy kjump.ko and vmlinux.bin to your Popcorn Hour USB drive (via FTP port 21, user: nmt / pass: 1234)
# Then run:
python scripts/quick_boot.py --ip 192.168.1.4
```

**What the script does automatically:**
1. 🧹 Quiesces stock background services and drops caches (**Gate 1**).
2. 📦 Stages Linux 4.9 into physical DDR2 DRAM via `kjump.ko` and verifies physical memory canaries (**Gate 2**).
3. ⚡ Arms the hardware watchdog safety lease and executes the in-RAM jump.
4. ⏱️ Waits ~7 seconds, connects to the newly booted Linux 4.9 root shell on port 2323, locks the watchdog keepalive, and drops you into an interactive terminal!

---

### Option 2: Step-by-Step Manual Staging

If you prefer to inspect every step over Telnet:

1. **Connect to stock Telnet:**
   ```bash
   telnet 192.168.1.4
   ```

2. **Quiesce background services & free RAM:**
   ```bash
   killall -9 syb_framework gaya nmbd smbd upnpd transmission-daemon 2>/dev/null
   sync && echo 3 > /proc/sys/vm/drop_caches
   free  # Confirm MemFree >= 70 MB
   ```

3. **Insert the in-RAM trampoline loader:**
   ```bash
   insmod /share/kjump.ko
   ```

4. **Stage the uncompressed kernel payload:**
   ```bash
   echo load > /proc/kjump
   cat /proc/kjump
   # Must report: Status: LOADED and WDT: ARMED
   ```

5. **Fire the jump into Modern Linux 4.9:**
   ```bash
   echo 1 > /proc/kjump
   ```

6. **Connect to your new root shell (within 7 seconds):**
   ```bash
   telnet 192.168.1.4 2323
   ```
   *Immediately touch `/tmp/keepalive` to hold the session active:*
   ```bash
   touch /tmp/keepalive
   ```

---

### ⚡ Power Management (Standby / Power Off / Wake)

To conserve power when you aren't using the box, use [`scripts/power_control.py`](scripts/power_control.py) (uses the built-in DavidBox `:8008` discrete power keys, and automatically warm-reboots back to Stock OS first if currently running Linux 4.9):

```bash
# Check current state (Stock OS, Linux 4.9, or Off/Deep Standby)
python scripts/power_control.py status --ip 192.168.1.4

# Network Standby (White -> Amber/Red LED, HDMI off, HDD spun down; wakeable over LAN)
python scripts/power_control.py standby --ip 192.168.1.4

# Wake back up over LAN (LED -> White)
python scripts/power_control.py on --ip 192.168.1.4

# Deep Power-Off (Solid Red LED, ~1W; cuts Ethernet — wake via IR remote or front button)
python scripts/power_control.py off --ip 192.168.1.4
```

---

### 🚨 Out-of-Band (OOB) Rescue via Port 8008 (Dead Telnet / Unmounted `/dev/pts`)

On factory Syabas firmware cold boot, vendor `telnetd` (port 23) frequently hangs:
* **The Root Cause:** Factory Syabas firmware does not mount `/dev/pts` on boot, causing vendor `telnetd` pseudo-terminal (`openpty()`) allocation to block forever in TCP `Recv-Q` (SYN-ACK establishes, but 0 bytes returned).
* **The OOB Solution:** Port 8008 (theDavidBox Command Server XML API in `syb_framework`) is always listening and provides root command injection:
  ```http
  GET /system?arg0=insert_key&arg1=<urlencoded_command>&arg2=4896
  ```
* **Instant 1-Second Shell Restoration:**
  Use [`scripts/launch_telnetd.py`](scripts/launch_telnetd.py) or execute via `curl`:
  ```bash
  # 1. Mount devpts
  curl "http://192.168.1.4:8008/system?arg0=insert_key&arg1=mkdir%20-p%20/dev/pts%20%26%26%20mount%20-t%20devpts%20devpts%20/dev/pts&arg2=4896"

  # 2. Symlink /share to USB drive
  curl "http://192.168.1.4:8008/system?arg0=insert_key&arg1=for%20d%20in%20/opt/sybhttpd/localhost.drives/USB_DRIVE*%3B%20do%20%5B%20-d%20%22%24d%22%20%5D%20%26%26%20ln%20-sf%20%22%24d%22%20/share%20%26%26%20break%3B%20done&arg2=4896"

  # 3. Spawn clean static BusyBox telnetd on port 2323
  curl "http://192.168.1.4:8008/system?arg0=insert_key&arg1=/share/busybox_stock%20telnetd%20-p%202323%20-l%20/bin/sh%20-b%200.0.0.0%20%26&arg2=4896"
  ```
  Immediately connects to a full root shell on port 2323 without touching power cables!

---

## 🛡️ The 4-Gate Safety Framework (Zero Bricks Guarantee)

To guarantee that the physical board can never be bricked by wrong writes, illegal instructions, or hung resets, every deployment passes 4 mandatory safety gates:

| Gate | Name | Purpose | Tool |
| :---: | :--- | :--- | :--- |
| **Gate 0** | **Static Disassembly Audit** | Scans binaries for banned addresses (`> 192 MB`, `0xAFF00000`) and verifies watchdog arming in assembly prior to staging. | `scripts/gate0_binary_safety.py` |
| **Gate 1** | **Board Quiescing Gate** | Terminates stock media services and drops caches to guarantee $\ge 70\text{ MB}$ clean RAM headroom before allocating staging pages. | `scripts/gate1_quiesce_board.py` |
| **Gate 2** | **Silicon Canary Gate** | Verifies `0xDEADBEEF` canaries and compares physical DDR2 DRAM entry opcodes against the binary before handover. | `scripts/gate2_stage_verify.py` |
| **Gate 3** | **Reboot Cleanliness Gate** | Validates `_machine_restart` hook restoring Yamon crossbars before watchdog trip, eliminating "half-brick" lockups. | `scripts/gate3_reboot_audit.py` |

---

## 💡 How It Works (For the Curious & Silicon Hackers)

Porting a modern kernel to the Sigma SMP8643 presented several deep silicon challenges. Here are the core discoveries that made this bringup possible:

```text
+--------------------------------------------------------------------------+
|                     Sigma Designs SMP8643 Memory Map                    |
+------------------------------------+-------------------------------------+
| Physical 0x00000000 - 0x03FFFFFF   | DSP Audio/Video DRAM (64 MB)       |
|                                    | (CPU writes dropped by controller!) |
+------------------------------------+-------------------------------------+
| Physical 0x04000000 - 0x0FFFFFFF   | System DDR2 DRAM (192 MB)          |
|                                    | -> CPU Physical Offset: +64 MB      |
|                                    | -> GBUS Crossbar Offset: 0x80000000 |
+------------------------------------+-------------------------------------+
| Physical 0x00060000 - 0x00061FFF   | On-Chip LRAM (8 KB SRAM)            |
|                                    | (Survives warm watchdog resets!)    |
+------------------------------------+-------------------------------------+
```

### 1. The GBUS DMA Crossbar Remapping Breakthrough (`CONFIG_TANGOX_REMAP=y`)
* **The Trap:** On the SMP8643, CPU physical addresses (`0x04000000`) are translated to GBUS crossbar physical address `0x80000000` via `CPU_remap[2]`. GBUS bus masters—including the Aurora NB8800 Ethernet MAC DMA—access DDR2 DRAM at **`0x80000000`**, not `0x04000000`.
* **The Solution:** We enabled `CONFIG_TANGOX_REMAP=y`, initialized `tangox_remap[64]` from Yamon registers in `prom.c`, and mapped all DMA operations in `dma-coherence.h` to GBUS `0x80xxxxxx`. Network packets and DMA transfers now operate at full Gigabit speed.

### 2. Solving the "Half-Brick" Warm Reset Lockup & XPU `LR_CPU_BOOTSEL`
* **The Trap:** The SMP8643 hardware watchdog resets the MIPS CPU core, but **never resets the GBUS `CPU_remap[0..7]` (`0xA006F000`) crossbar registers**—and stock Linux overwrites `remap[0]` with DRAM (`0x84000000`) instead of Yamon ROM (`0x1FC00000`). Furthermore, on-chip LRAM offset `0x00061950` (`LR_CPU_BOOTSEL`) is read by the XPU security processor on soft reset; zeroing it halts the CPU in BIST.
* **The Solution:** In [`arch/mips/tangox/setup.c`](https://github.com/sdoolman/linux-tangox/blob/pch-a210-4.9/arch/mips/tangox/setup.c), `tangox_machine_restart()` explicitly restores `remap[0] = 0x1FC00000` (`REMAP0_BASE`), `remap[1] = 0x00000000`, and `tangox_boot_remap[2..7]` before triggering a 100 µs 32-bit GBUS watchdog trip (`0x1FD04` / `0x1FD00`), while keeping all LRAM diagnostics strictly outside `0x00061940–0x00061FFF`.

### 3. Fixing the Upstream `generic-chip` Level-IRQ Storm (`irq-tango` + `nb8800`)
* **The Trap:** In Linux 4.9's `kernel/irq/generic-chip.c`, `irq_gc_mask_disable_reg_and_ack()` mistakenly wrote the bitmask to `ct->regs.mask` (`0x00`, read-only `IRQ_STATUS`) instead of `ct->regs.disable` (`0x24`, `IRQ_EN_CLR_HI`). On physical SMP8643 silicon, level-triggered Ethernet IRQ 38 was never masked in hardware during NAPI polling (`disable_irq_nosync`), locking the CPU in a multi-million-IRQ/sec interrupt storm upon the first ARP exchange.
* **The Solution:** Fixed `irq_gc_mask_disable_reg_and_ack()` to write `ct->regs.disable` with memory barriers, wired `ct[0].chip.irq_mask_ack = irq_gc_mask_disable_reg` in `drivers/irqchip/irq-tango.c`, paired balanced `disable_irq_nosync()` / `enable_irq()` across NAPI scheduling in `nb8800.c`, and restored `dma_cache_inv()` in `nb8800_receive()` (since `cpu_needs_post_dma_flush()` is `0` on MIPS `CPU_74K`).

### 4. Vitesse VSC8601 RGMII Skew & On-Chip LRAM Crash Recorder (`0x00061840`)
* **PHY Tuning:** Configures VSC8601 RGMII clock-to-data skew (`28E = 0xA036`, Standard Reg `23 = 0x1100`) and preserves the upper clock-inversion nibble `0xf0` in NB8800 `PAD_MODE`.
* **LRAM `kmsg_dumper`:** SMP8643 on-chip LRAM spans 8 KB (`0x00060000–0x00061FFF`) and survives warm resets. `tangox_kmsg_dumper` records Oops/Panic logs into unused LRAM `0x00061840–0x000618FF` alongside `/init` milestones at `0x00061900–0x0006193C`.

---

## 🧰 Repository Structure

```text
pch-a210-modern-linux/
├── .github/workflows/
│   ├── build.yml               # Automated CI linting and toolkit packaging
│   ├── build-musl-station.yml  # Musl MIPS32r2 cross-compilation & qemu-user-static verification
│   └── release.yml             # Automated tagged GitHub Release publisher (with SHA256SUMS)
├── initramfs/
│   └── init                    # Two-stage loopback init script with Dropbear, swap & rescue shell
├── kjump/
│   ├── kjump_main.c            # Safe in-RAM DRAM injector kernel module
│   ├── trampoline.S            # MIPS cache flush & CPU jump trampoline
│   └── Makefile                # Kbuild module Makefile
├── qemu/
│   └── tangox.c                # Sigma SMP8643 TangoX QEMU machine model source
├── scripts/
│   ├── make_station_image.py   # Popcorn Hour station ext4 image & swap image generator
│   ├── quick_boot.py           # 1-Click automated boot orchestrator
│   ├── power_control.py        # LAN standby / deep power-off / wake controller
│   ├── gate0_binary_safety.py  # Gate 0: Static disassembly audit
│   ├── gate1_quiesce_board.py  # Gate 1: Live RAM quiescing & memory audit
│   ├── gate2_stage_verify.py   # Gate 2: In-RAM staging & canary verification
│   ├── gate3_reboot_audit.py   # Gate 3: Clean reboot & remap restoration check
│   ├── trigger_jump.py         # Direct in-RAM jump trigger & acquisition
│   ├── board_shell.py          # Fast interactive Telnet shell (port 2323)
│   ├── launch_telnetd.py       # OOB port 8008 BusyBox telnetd launcher
│   ├── read_flight_recorder.py # Post-mortem on-chip LRAM telemetry reader
│   ├── read_lram_http.py       # Read LRAM telemetry over port 8008 HTTP
│   └── streamline_init.py      # Initramfs /init helper utility
└── README.md                   # This documentation
```

---

## 🖥️ Virtual Emulation via QEMU (`tangox`)

You can test and verify kernel images, initramfs changes, USB storage, and warm watchdog reboots without physical hardware using our silicon-accurate **Sigma Designs SMP8643 ES3 (`-M tangox`)** machine model for QEMU 8.2.0:

* **Exact Silicon Parity:** Models `SMP8643 ES3` (`0x8643` / `0x0003`), MIPS 74Kf rev `0x00019749` (`CP0_Config7.WII`, 32 KB 4-way 32-byte I$/D$ caches), full 27 MHz XTAL + PLL0/PLL1/PLL2/premux/sysmux clock tree (`CPU clock 661500000 Hz`, zero `WARN_ON` traces), unwritable 64 MB DSP DRAM sink (`0x00000000–0x03FFFFFF`), persistent 8 KB On-Chip LRAM (`0x00060000–0x00061FFF`), 27 MHz Hardware Watchdog (`0x1FD00`/`0x1FD04`) with warm-reset silicon guards (`CPU_remap[0] == 0x1FC00000` & `LR_CPU_BOOTSEL != 0`), dynamic GBUS crossbar DMA translation, async NB8800 Gigabit Ethernet + VSC8601 RGMII PHY (MDIO 1, including ActiPHY sleep guard), integrated USB 2.0 EHCI (`0x21400`, IRQ 40) + USB 1.1 OHCI (`0x21500`, IRQ 39) + USB PHY (`0x21700`), and dual Synopsys DWC SATA controllers (`0x23000`/`0x23800`).

### Building QEMU with TangoX Model
```bash
sudo apt-get install -y libslirp-dev ninja-build pkg-config libglib2.0-dev libpixman-1-dev
git clone -b v8.2.0 https://github.com/qemu/qemu.git
cp pch-a210-modern-linux/qemu/tangox.c qemu/hw/mips/
# 1. Register tangox.c in qemu/hw/mips/meson.build:
#    mips_ss.add(files('bootloader.c', 'mips_int.c', 'tangox.c'))
# 2. Enable sysbus USB controllers in qemu/configs/devices/mips-softmmu/common.mak:
#    CONFIG_USB_EHCI_SYSBUS=y
#    CONFIG_USB_OHCI=y
cd qemu && mkdir build && cd build
../configure --target-list=mipsel-softmmu --enable-slirp --disable-docs --disable-gtk --disable-sdl
ninja qemu-system-mipsel
```

### Running the Virtual Machine
```bash
./qemu-system-mipsel \
  -M tangox \
  -cpu 74Kf \
  -m 192M \
  -kernel /path/to/vmlinux \
  -nographic \
  -nic user,model=nb8800,hostfwd=tcp::2222-:22,hostfwd=tcp::2323-:23 \
  -drive if=none,id=usbstick,format=raw,file=/path/to/usb_drive.img \
  -device usb-storage,drive=usbstick
```
* **Dropbear SSH**: Available on `localhost:2222` (`ssh -p 2222 root@127.0.0.1`).
* **Telnet Root Shell**: Available on `localhost:2323` (`telnet 127.0.0.1 2323`).
* **Virtual USB Drive**: Auto-detected as `/dev/sda` via OHCI/EHCI and auto-mounted on `/share` by `/init`.

---

## 🛠️ For Developers: Compiling from Source & CI Toolchains

* **Userspace Musl CI (`.github/workflows/build-musl-station.yml`):** Cross-compiles static Dropbear SSH and BusyBox with `mipsel-unknown-linux-muslsf` using `-Os -march=mips32r2 -mtune=74kc -msoft-float -mno-odd-spreg -Wa,-mno-fix-loongson3-llsc -static -no-pie`, disables `CONFIG_MONOTONIC_SYSCALL` in BusyBox (preventing `clock_gettime64` `ENOSYS` errors on Linux 4.9 + musl 1.2+), and verifies the resulting MIPS32r2 soft-float binaries under `qemu-mipsel-static`.
* **Kernel CI (`linux-tangox/.github/workflows/kernel-ci.yml`):** Uses `ccache` + `-j$(nproc)` and enforces Gate 3 assertions (`0x84000400` entry point, `CONFIG_TANGOX_REMAP=y`, and `tangox_machine_restart` linkage).

### 1. Build the Linux 4.9 Kernel
Kernel source is maintained in our fork: **[`sdoolman/linux-tangox`](https://github.com/sdoolman/linux-tangox)**.

```bash
# In Ubuntu / Debian / WSL2:
sudo apt-get install -y gcc-mipsel-linux-gnu binutils-mipsel-linux-gnu bc bison flex libelf-dev libssl-dev

git clone https://github.com/sdoolman/linux-tangox.git
cd linux-tangox

# Configure and compile
make ARCH=mips CROSS_COMPILE=mipsel-linux-gnu- pch_a210_defconfig
make -j$(nproc) ARCH=mips CROSS_COMPILE=mipsel-linux-gnu- vmlinux
mipsel-linux-gnu-objcopy -O binary vmlinux vmlinux.bin
```

### 2. Build the `kjump.ko` Module
```bash
cd pch-a210-modern-linux/kjump
make KDIR=/path/to/vendor-2.6.22-kernel ARCH=mips CROSS_COMPILE=mipsel-linux-gnu-
```

---

## 🤝 Contributing: Step-by-Step Guide

Contributions are warmly welcomed—and **you don't need physical Popcorn Hour hardware** to start! Our silicon-accurate QEMU (`-M tangox`) model lets you prototype and verify kernel, initramfs, and userspace changes in seconds.

### How to Contribute
1. **Fork & Clone:**
   - Toolkit, initramfs, scripts & QEMU model: [`sdoolman/pch-a210-modern-linux`](https://github.com/sdoolman/pch-a210-modern-linux)
   - Linux 4.9 LTS kernel (`pch-a210-4.9` branch): [`sdoolman/linux-tangox`](https://github.com/sdoolman/linux-tangox)
2. **Prototype & Verify in QEMU (`-M tangox`):**
   - Build `qemu-system-mipsel` with `qemu/tangox.c` (see the QEMU section above) and boot your `vmlinux` / `initramfs` / virtual USB image (`-drive` + `-device usb-storage`).
   - Confirm zero kernel `WARN_ON` traces, clean `eth0` link-up, and clean `reboot -f` warm watchdog reset (no `[TANGOX SILICON GUARD]` errors).
3. **Run Local Hygiene Checks:**
   ```bash
   python3 -m py_compile scripts/*.py
   sh -n initramfs/init
   ```
   - For MIPS userspace binaries, always compile with `-march=mips32r2 -mtune=74kc -msoft-float -mno-odd-spreg -Wa,-mno-fix-loongson3-llsc -static -no-pie` and verify under `qemu-mipsel-static`.
4. **Open a Pull Request:**
   - Push your branch and open a PR—GitHub Actions will automatically run **Toolkit CI**, **Musl Station CI** (with `qemu-mipsel-static` + `readelf -A` checks), and **Kernel CI** (with Gate 3 checks).
5. **Physical Silicon Sign-Off (Optional):**
   - If you have physical SMP864x hardware, run the **4-Gate Safety Framework** (`gate0` → `gate3`) before in-RAM `kjump.ko` testing. Never write to `/dev/mtd*` or `/dev/sigmblock*`.

### Areas Where You Can Help:
* 🧪 **Device Fleet Testing:** Test `kjump` and the bringup sequence on other SMP864x/SMP865x models (Popcorn Hour A-200, C-200, C-300, or Western Digital TV Live).
* 🐧 **Root Filesystem / Alpine Linux:** Help package a lightweight Alpine Linux or Debian root filesystem on USB storage (`pch_station.img`).
* 🎬 **Hardware Media Engine (SMPlayer / DSP):** Reverse engineer the Tango3 DSP video firmware loader (`xfload`) under Linux 4.9 for native 1080p hardware video playback!
* 🐛 **Bug Reports & Feedback:** Open an issue or submit a pull request!

---

## ⚖️ License & Disclaimer

* **License:** [MIT License](LICENSE). Free and open-source.
* **Disclaimer:** *Popcorn Hour* and *Syabas* are trademarks of Cloud Media / Syabas Technology. *Sigma Designs* is a trademark of its respective owners. This is an independent community project and is not affiliated with or endorsed by Syabas Technology or Cloud Media.
