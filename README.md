# Main_MiSTer Main Binary and Wiki Repo

This repo serves as the home for the MiSTer Main binaries and the Wiki.

For the purposes of getting google to crawl the wiki, here's a link to the (not for humans) [crawlable wiki](https://github-wiki-see.page/m/MiSTer-devel/Wiki_MiSTer/wiki)

If you're a human looking for the wiki, that's [here](https://github.com/MiSTer-devel/Wiki_MiSTer/wiki)

To compile this application, read more about that [here](https://mister-devel.github.io/MkDocs_MiSTer/developer/mistercompile/#general-prerequisites-for-arm-cross-compiling)

This version has been modified to add support for MiSTer Floppy, SCP and IPF support - see https://mister.robsmithdev.co.uk

## Hybrid cores

A hybrid core runs part of the machine on one of the board's ARM cores, beside the FPGA, and needs Main's help to
start and serve it. This Main carries one: BigMig. Every other core runs as it does under upstream's Main.

### BigMig

[BigMig](https://github.com/raparici/BigMig-Emu68A9) is the Amiga core whose 68k CPU is the Emu68 JIT running on an
ARM core beside the FPGA. Its Main side lives in `support/bigmig/`, a peer of the other machines in `support/`, and
reaches upstream's files through short `is_bigmig()` hooks. It adds:

- the BigMig OSD pages, its own configuration file format and Check Updates;
- the Emu68 loader: the firmware started on the second ARM core, and its health watched;
- bigmigHD (the guest's disks and CD images, with MBR-partitioned PiStorm / Emu68 cards), the MiSTer Share and
  16-bit AHI audio with MP3 decoding for MHI;
- the ZZ9000 RTG and network functions, Host Speed (the ARM clock) and a USB / input watchdog.

One source tree builds for two boards:

| board | target | build | runs as |
|---|---|---|---|
| **DE10-Nano** (Cyclone V, 2 x Cortex-A9) | `TARGET=de10` (the default) | Debian bullseye, gcc 10.2.1 armhf: `make BASE=arm-linux-gnueabihf CC="arm-linux-gnueabihf-gcc -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard"` | `MiSTer_BigMig`, beside the stock `MiSTer` |
| **DE25-Nano** (Agilex 5, 2 x Cortex-A76 + 2 x Cortex-A55) | `TARGET=de25` | an aarch64 Ubuntu 22.04 (jammy) userland, the board's (glibc 2.35), with `build-essential zlib1g-dev libbz2-dev libbluetooth-dev`: `make TARGET=de25 CC=gcc LD=ld STRIP=strip SYSROOT=` (an aarch64 cross toolchain sets `BASE=` and a jammy `SYSROOT=` instead) | `MiSTer` and `MiSTer_BigMig` on [Misterio-DE25](https://github.com/raparici/Misterio-DE25) |

On the DE10-Nano, BigMig runs on Linux 5.15 and 6.18. The DE25-Nano target is the arm64 / Agilex 5 platform layer
(`de25/`: the core loader on the lightweight bridge, the `/dev/mem` access rules of a 64-bit kernel, the board's fan
control) plus BigMig's DE25 layer (`support/bigmig/de25/`: Emu68 on a Cortex-A76 through the `bigmig_amp` kernel
module, the A55 CPU contract, Host Speed). It is all under `MISTER_DE25` / `BIGMIG_DE25`, so the DE10-Nano build is
unchanged by it. `de25/kmod/` holds the two kernel modules the DE25-Nano Main loads (GPL-2.0).

#### Credits

- **Main_MiSTer**: Alexey Melnikov (Sorgelig) and the MiSTer contributors; this repository is their Main with BigMig
  added.
- **Minimig**: Dennis van Weeren, Jakub Bednarski, Tobias Gubener, Sorgelig (Alexey Melnikov), Rok Krajnc and
  contributors. BigMig's boot screen, configuration, OSD pages and Share server start from Minimig's own files in
  `support/minimig/` and `menu.cpp`, and keep their credits.
- **Minimig Hybrid**: Mark Watson, the first hybrid Minimig, which this one follows.
- **Emu68**: Michal Schulz, the JIT that BigMig's firmware ports to the ARM cores.
- **MiSTer Share** (`MiSTerFileSystem`): Sorgelig (Alexey Melnikov), from Niklas Ekström's a314 original.
- **ZZ9000**: MNT Research GmbH / Lucie L. Hartmann and contributors, the card whose RTG and network functions BigMig
  models.
- **minimp3**: lieff and contributors (CC0), the MP3 decoder behind MHI (`support/bigmig/minimp3.h`).
- **The DE25-Nano target** builds on two earlier ports of Main to the DE25-Nano:
  - **Retro25** (worstcasebc, GPL-3.0-or-later): the core load through a configfs device-tree overlay, the
    exec-in-place restart, the guarded `getappname()`, the Device-safe `/dev/mem` copies, and its Main patches 0001
    (RDB fields), 0003 (64-bit pointers and types), 0006 (x86 DDR) and 0009 (x86 share).
  - **MiSTer-DE25-Nano** (ahmadexp, GPL-3.0): its Main patches 0001 (aarch64 build, ucontext, TD0), 0004 (fpga-region
    configfs loader), 0011 (core switch under systemd), 0027 (the 16-row OSD re-asserted) and 0030 (safe access to
    the reserved DDR), and the `MISTER_DE25` macro name.
  - **An early MiSTer port to the DE25-Nano**, with a Minimig already partly running on it, which we met along the
    way: Kasper Olesen.

  Each is also credited in the source, where it is used.

BigMig's Main code: Ruben Aparicio (@raparici).

#### Licence

GPL-3.0, as upstream. `de25/kmod/`: GPL-2.0 (SPDX lines in each file). `support/bigmig/minimp3.h`: CC0.

#### Community

Questions, test builds and discussion: Discord, https://discord.gg/sJe9tj6cN
