# Main_MiSTer Main Binary and Wiki Repo

This repo serves as the home for the MiSTer Main binaries and the Wiki.

For the purposes of getting google to crawl the wiki, here's a link to the (not for humans) [crawlable wiki](https://github-wiki-see.page/m/MiSTer-devel/Wiki_MiSTer/wiki)

If you're a human looking for the wiki, that's [here](https://github.com/MiSTer-devel/Wiki_MiSTer/wiki)

To compile this application, read more about that [here](https://mister-devel.github.io/MkDocs_MiSTer/developer/mistercompile/#general-prerequisites-for-arm-cross-compiling)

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

| board | build | runs as |
|---|---|---|
| **DE10-Nano** (Cyclone V, 2 x Cortex-A9) | Debian bullseye, gcc 10.2.1 armhf: `make BASE=arm-linux-gnueabihf CC="arm-linux-gnueabihf-gcc -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard"` | `MiSTer_BigMig`, beside the stock `MiSTer` |

On the DE10-Nano, BigMig runs on Linux 5.15 and 6.18.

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

BigMig's Main code: Ruben Aparicio (@raparici).

#### Licence

GPL-3.0, as upstream. `support/bigmig/minimp3.h`: CC0.

#### Community

Questions, test builds and discussion: Discord, https://discord.gg/sJe9tj6cN
