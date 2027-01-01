# POM68K — Macintosh 68k emulator

POM68K emulates classic Macintosh computers from the 68000 Macintosh 128K to
the 68040 Quadra 950. The project currently provides **58 machine profiles on
16 hardware platforms**, and every listed profile boots to the Finder with the
matching ROM and system media.

> **POM68K is alpha software.** The core of the emulation already works well,
> but a lot of work remains before it reaches the quality we want. Expect
> bugs, missing features and changes between versions, and keep a copy of any
> disk image you care about.

The goal is broader than the current catalogue: **support every 68k
Macintosh**. The compiled source of truth for present coverage is
[`src/MachineCatalog.h`](src/MachineCatalog.h).

> **ROMs and system disks are copyrighted and are never distributed with
> POM68K.** You must provide your own dumps and disk images.

![A Macintosh LC II running System 7.5.5 in POM68K, with the disk library docked beside it](docs/images/lcii-gistperso-disques.png)

*Macintosh LC II, System 7.5.5: the Finder on its own volume, and POM68K's
Disk Library docked beside it — floppy drives, the CD bay and the six SCSI
bays, hot-swappable where the hardware allows. The capture predates the
English UI labels.*

![A Quadra 950 running DOOM II at 640×480 in 8-bit color in POM68K](docs/images/quadra950-doom2.png)

*Quadra 950, 68040 at 33 MHz: DOOM II at 640×480 in 8-bit color through the
accelerated engine, the DAFB frame buffer and the 53C96 SCSI chain. The
capture dates from POM68K 0.2, on the previous CPU core and its JIT.*

## Contents

- [Highlights](#highlights)
- [Quick start](#quick-start)
- [ROMs and machine profiles](#roms-and-machine-profiles)
- [Media and persistent files](#media-and-persistent-files)
- [Controls and menus](#controls-and-menus)
- [CPU engines and JIT policy](#cpu-engines-and-jit-policy)
- [AppleTalk and host file exchange](#appletalk-and-host-file-exchange)
- [Host serial ports](#host-serial-ports)
- [Build and test](#build-and-test)
- [Strict AArch64 LLE mode](#strict-aarch64-lle-mode)
- [Project documentation](#project-documentation)

## Highlights

- Macintosh 68000, 68020, 68030 and 68040 families, including compact Macs,
  desktop systems, towers, all-in-ones, the Macintosh Portable, the
  PowerBook 100, 140, 145, 145B, 150, 160, 165, 165c, 170, 180 and 180c, and
  the PowerBook Duo 210, 230, 250, 270c, 280 and 280c.
- Dirk Hoffmann's Moira interpreter, with a short queue of local patches, as
  the accuracy reference. On 68040 Macs, and on 68030 Macs where the host is
  AArch64, an accelerated engine runs by default; every other family runs the
  interpreter (see
  [CPU engines and JIT policy](#cpu-engines-and-jit-policy)).
- IWM, SWIM1 and SWIM2 floppy support; SCSI disks and CDs; writable DiskCopy
  4.2, DART, MOOF and raw floppy images; persistent PRAM and save states.
- Built-in AppleTalk services: AppleShare, LaserWriter spooling and MacIP
  user-mode networking, with no privileged host setup.
- Firmware-level emulation for supported ADB, Egret and Cuda controllers when
  the required user-provided firmware is present, with an explicit HLE/LLE
  status in the interface.
- Linux x86-64/AArch64, macOS Universal 2 and Windows x64 packages.

### New in 0.3

- **Booting from IDE**: the Quadra 630 and the LC/Performa 580 start from
  their ATA disk with nothing on the SCSI bus. POM68K writes no driver of
  its own — the guest's own Drive Setup partitions the disk and installs
  Apple's `Apple_Driver_ATA`, exactly as it would on the real machine.
- **Audio CDs play.** A disc with audio tracks mounts, and Mac OS starts the
  music itself; the drive decodes it and puts it on its own analog lead, the
  way an AppleCD does, so it never passes through the sound chip. The Sound
  control panel's CD volume reaches the drive, and every board advances its
  transport on machine time.
- **Cabinet mode and the CRT glass**, ported from NeoST: Ctrl+Alt+F throws
  the machine onto the whole monitor, with light, arcade and phosphor
  presets and every slider live. Ctrl+Alt+G grabs the mouse.
- **The interface is under test.** The peripheral and diagnostic windows, the machine window with
  its menu bar, dashboard, screen surface and keyboard, the disk-bay
  bindings the six runners used to copy by hand, and the save-state pass all
  the way to the file written and read back.
- **AppleTalk**: a file server renamed while the guest is connected is found
  and remounted through the Chooser; MacIP reads a guest's TCP window-scale
  option.
- **The Color Classic's boot chime** comes out of the Sonora-class sound
  chip, with its DFAC2 answering as the hardware does.
- **The Macintosh 128K and 512K launch an application**, and the Plus boots
  System 3.3 from an 800 K floppy in either drive.
- Save states are format v18; the CD transport and the ATA task file travel
  with them.

### New in 0.3.7

- **External drives on macOS**: the file browsers no longer stop at a broken
  link, so `/Volumes` shows, and a **Go to…** menu lists your home folder and
  every mounted volume.
- **Your own disks are left alone**: the guest agent that mounts and unmounts
  disks while the Mac runs is added to your disk image only when you ask, its
  messages are in English, and it quits by itself in another emulator. To
  remove the copy an earlier version left, see
  [Media and persistent files](#media-and-persistent-files).
- **68030 Macs run accelerated by default** through `native030`: on AArch64
  (Apple Silicon, Raspberry Pi, other ARM Linux hosts) since 0.3.7, on x86-64,
  Windows included, after it. On an M4 most of them start in about half the
  interpreter's time or less; the IIfx gains less.
- **Floating point is accelerated too** after 0.3.7: Speedometer's FPU
  benchmarks on an LC II take a third of the interpreter's time on an M4.
- **68040 Macs are faster too**, and the macOS package now includes
  `native040`: on the M4 a Centris 650 or a Quadra 630 starts in about a
  sixth of the interpreter's time.
- **Devices are run at their next event** on most boards instead of every few
  cycles, and the accelerated engine skips the time a Mac spends waiting for one.

### New in 0.3.6

- **Seventeen more profiles, 58 in all on 16 hardware platforms**: the
  PowerBook Duo 210, 250, 270c, 280 and 280c; the PowerBook 140, 145, 145B,
  150, 160, 165, 165c, 170, 180 and 180c; the Macintosh Portable and the
  PowerBook 100. The PowerBook 140, 145, 145B, 160, 165, 165c, 170, 180 and
  180c, the Portable and the PowerBook 100 run their real M50753 Power
  Manager firmware and do not start without it; the 165c and 180c also
  need their video declaration ROM (see
  [Additional firmware](#additional-firmware)).
- **Sleep and wake** on the Duos: **Machine → Close lid** lets Mac OS sleep,
  and a key wakes the machine. On the Portable and the PowerBook 100, sleep
  from the Finder's **Special → Sleep** and wake with a key.
- **External monitor on the PowerBook 160, 165, 180, 165c and 180c**: a
  13-inch RGB display, 640×480 in 256 colors, alongside the built-in panel.
  Choose it from the Dashboard or with `POM68K_MONITOR=640`.
- **Display Card 8•24** in the Mac II, II FDHD, IIx and IIcx
  (`POM68K_VIDEO_CARD=8-24`), with 12- to 21-inch color monitors. The Mac II
  family's pointer now moves under System 7, which it never did before.
- **ROM Status** (**Machine → ROM Status…**) checks every ROM and firmware
  dump by SHA-256. It downloads missing ones when you click, from POM68K's
  archive.org item or RetroBIOS, and imports files, folders or zips such as
  MAME romsets. A profile now starts from any ROM revision catalogued for
  it. **Peripherals → Abstraction levels…** shows what runs at low or high
  level. The bare LC II, with no 68882 (`POM68K_NOFPU=1`), boots.
- **A new CPU core**: Dirk Hoffmann's upstream Moira, plus a short queue of
  local patches (`extern/moira/patches/`). Many of POM68K's fixes have been
  merged upstream. The interpreter is still the accuracy reference.
- **Accelerated execution is being rebuilt on that core.** On 68040 Macs
  the default is `native040`, which compiles the guest's code to host code,
  or the portable `direct040` where `native040` is not built. `direct040`
  first: in the release
  configuration it takes 18 to 22 % less time than the interpreter on the
  Quadra 605 bench on the project's x86-64 host, depending on run length
  (measured on 22 December 2026, after it learned more instructions —
  MULU.W/MULS.W, the 68020 full-format indexed operands, memory-indirect
  JSR, MOVE of an immediate to `-(An)` and `(d16,An)` — and a faster memory
  probe); on an Apple M4 it took 24 to 34 % less (16 and 18 December 2026,
  not measured since).
  `native040` is faster still: on the M4 it took 36 to 66 % less time than
  `direct040` (24 December 2026), and it is the default since 25 December
  2026 (`POM68K_JIT_BACKEND=direct040` goes back). It
  is compiled only for a single AArch64 or x86-64 target outside Windows:
  the Linux packages and such source builds include it; the Windows package
  and the Universal macOS package do not.
- **68030 Macs run on the interpreter**, like the 68000 and 68020 Macs.
  The `a64` and `x64` code generators that 0.3.5 used for them outside
  Windows are gone (0.3.5 ran the portable `threaded` engine on Windows).
  Expect the 68030 Macs 0.3.5 already emulated (the IIx, IIcx and SE/30,
  the IIci, IIsi, IIvx, IIvi and IIfx, the LC II, LC III and LC 520
  families, the Classic II, Color Classic and Macintosh TV, and the
  PowerBook Duo 230) to run slower than in 0.3.5 on Linux and macOS; no
  same-process comparison with 0.3.5 has been made. The new 68030
  PowerBooks and Duos run on the interpreter too. On the project's x86-64 host, the LC II bench ran at 6.22× real
  time under the old `x64` generator (2 September 2026) and at 2.04× under
  the interpreter (29 November 2026); these are separate measurements on
  different trees and workloads, not a comparison.
- **Session files** may name `backend = direct040` or `native040`; a 0.3.5
  session naming `a64` or `x64` still opens and falls back to `auto`.
- **Strict AArch64 LLE mode (`--lle-aarch64`) is not usable in this
  release**: its qualification still requires 0.3.5's native AArch64
  generator (see [Strict AArch64 LLE mode](#strict-aarch64-lle-mode)).
- **Save states are format v45.** States saved by 0.3.5 (v28) are refused:
  finish those sessions in 0.3.5, or start them again.

### New in 0.3.5

- **Set Up a Macintosh…** guides a first launch: model, ROM and startup
  disk, validated before the machine starts. The product UI is in English.
- **Save states include disk content**: format v28 records each writable
  SCSI and IDE disk's content through `DiskTimeline`, and restoring a state
  rewinds the disk to it. Older formats are refused.
- **Two more profiles**: the Macintosh 512Ke and the Macintosh II FDHD,
  each with its own save-state identity.
- **Floppy media**: MOOF bitstream and flux images, DART import and
  write-back, and GCR sector tags kept through DiskCopy 4.2 images and
  save states.
- **Session files** reopen a configured machine (`--session=<file>`).
- **Type text** types host text into the guest on machine time and reads the
  guest's clipboard back.
- **Serial ports** window: per-port endpoints, a built-in terminal, and
  loopback TCP on every desktop host, Windows included.
- **Debugger** window: registers, memory and disassembly, breakpoints,
  watchpoints, exception stops, step over/out and histories.
- The SE and SE FDHD can be fitted with their optional second internal
  floppy drive; drive B now exists only on the profiles whose hardware has
  a port for it.
- A pressed CD with a cue sheet mounts with its audio tracks; the
  LaserWriter prints to a chosen CUPS queue and reports its live status.

POM68K uses Dirk Hoffmann's [Moira](https://github.com/dirkwhoffmann/Moira)
CPU core: his `master` at the commit recorded in `extern/moira/patches/BASE`,
plus a queue of local patches, one commit each, written for upstream pull
requests ([`extern/moira/patches/`](extern/moira/patches/); inventory and
history in [`extern/moira/POM68K_VENDOR.md`](extern/moira/POM68K_VENDOR.md)).

## Quick start

### Use a release package

Download a package from the
[GitHub Releases page](https://github.com/habib256/pom68k/releases), place your
ROMs and media in the data directories described below, then launch POM68K.

| Package | Target |
|---|---|
| `POM68K-<version>-x86_64.AppImage` | Linux x86-64, glibc 2.27 or newer |
| `POM68K-<version>-aarch64.AppImage` | Linux AArch64, including Raspberry Pi 3/4/400/5 with a desktop |
| `POM68K-macOS-v<version>.dmg` | macOS 11 or newer, Universal 2 |
| `POM68K-Windows-v<version>.zip` | Windows x64, self-contained |

Tagged releases build those four packages. The **Raspberry Pi package
(-mcpu)** workflow can additionally create a board-specific AppImage and a
`tar.gz` for Pi OS Lite or kiosk installations. The generic release AppImage
is normally preferable on Pi 4/400; see
[`docs/RASPBERRY_PI.md`](docs/RASPBERRY_PI.md) for the comparison (its figures
predate the current CPU core and have not been re-measured on it).

No package contains a ROM. If no usable ROM is loaded, **Set Up a
Macintosh** opens above the built-in 68000 demo. Choose a model, browse to
your ROM and system-disk image, then click **Start Macintosh**. It validates
the setup and explains any problem; **Check setup** is optional. The guide
checks ROM size and profile selection, media presence and floppy/hard-disk
choice; it cannot prove that the image
contains a bootable, compatible Mac OS. **Continue demo** dismisses it.
Reopen it from **Machine → Set Up a Macintosh…** to prepare another machine.
When no ROM is found for the chosen model, the guide offers **Download ROMs
for this Mac…** and **ROM Status…** (see [Downloading or importing
ROMs](#downloading-or-importing-roms)); nothing is downloaded until you click.

Data placement depends on the package:

| Host/package | Data directory |
|---|---|
| Linux AppImage | A directory containing `roms/`, `hdv/` or `disks35/` beside the AppImage; otherwise a matching launch directory; otherwise `$XDG_DATA_HOME/POM68K` or `~/.local/share/POM68K`. `POM68K_DATA_DIR=<path>` overrides this search. |
| macOS application | `~/Library/Application Support/POM68K` |
| Windows zip | The working directory, normally the directory containing `POM68K.exe` when opened from Explorer |
| Source build | The repository root, or another working directory containing the data folders |

A typical data tree is:

```text
roms/          Macintosh ROMs and optional controller firmware
hdv/           SCSI hard-disk and CD images
disks35/       floppy images
AppleShare/    host files exported through built-in AFP
```

The selected data directory is printed on stderr by the Linux launcher.

### Build locally

```bash
./setup_imgui.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
./build/POM68K
```

`setup_imgui.sh` fetches the pinned Dear ImGui docking release and creates the
build directory. See [Build and test](#build-and-test) for dependencies,
headless builds and test tiers.

### Launch a specific machine

The general command line is:

```text
POM68K [options] [ROM] [boot medium] [additional media...]
```

Examples:

```bash
./build/POM68K roms/macplus.rom disks35/Disk605.dsk hdv/HD20SC.vhd
./build/POM68K roms/maclcii.rom hdv/boot.vhd hdv/data.vhd
./build/POM68K --machine-profile=q605 roms/quadra605.rom hdv/MacOS-8.1-boot.vhd
./build/POM68K --machine-profile=mac512ke roms/macplus.rom "disks35/System 3.3.dsk"
./build/POM68K --machine-profile=maciifdhd roms/mac2fdhd.rom hdv/HD20SC.vhd
./build/POM68K --version
```

**Machine → Type text...** types text into the guest as key presses
(paste the host clipboard, choose the guest's keyboard, US or French AZERTY)
and reads the guest's own clipboard back for copying to the host.
**Paste clipboard** keeps whole UTF-8 characters and warns if the editor
fills up. **Read guest clipboard** waits for the Mac to respond before
accepting another request. **Copy to host** copies all the retrieved text,
even when the preview shows only the beginning.

A configured machine can be saved as a session file (**Machine → Session →
Save session...**) and reopened from the same submenu or with
`./build/POM68K --session=sessions/lcii.pomsession`. The file is plain
`key = value` text listing the profile, ROM, media, engine, network, serial
and display choices; paths are relative to the file. Options and media given
on the command line override the session's. `src/SessionFile.h` lists the
keys.

For Plus, SE, SE FDHD and Classic, the positional media layout is
`[ROM] [floppy] [SCSI disk]`. The 128K, 512K and 512Ke take `[ROM] [floppy]` only:
they have no SCSI bus, so a volume passed to them would be a disk the guest
could never see. Other platforms use `[ROM] [boot volume]
[additional media...]`; additional SCSI disks are attached at IDs 1 through 6.

Without an explicit ROM, POM68K looks for `roms/maclcii.rom`, an LC II CRC in
the `roms/` tree, `roms/macplus.rom`, `roms/macii.rom`,
`roms/quadra605.rom`, then Mac II and Quadra 605 CRCs. If no ROM is found, it
runs a built-in 68000 framebuffer demo and opens the preparation guide.

## ROMs and machine profiles

ROM dispatch uses file size followed by the big-endian checksum stored in the
first four bytes. A ROM shared by several models can be paired with a profile
through the **Machine** menu or `--machine-profile=<slug>`.

The 512Ke keeps 512 KB soldered RAM, M0110 input and an 800K drive, without
SCSI. The II FDHD keeps the II's 68020 and adds SWIM/1.44 MB mechanisms; it
does not select a 68030. Both have separate save-state identities.

POM68K searches the working directory, the executable directory and its
parent. Recursive signature discovery matches the hexadecimal CRC in the
**filename**; it does not hash unnamed files. Use the canonical path below,
include the CRC in the filename, or pass the ROM explicitly.

### ROM to machine table

Bold text is the default profile for a shared ROM.

| ROM size | Header checksum | Machine profiles | Profile slug when shared |
|---|---|---|---|
| 64 KB | `28BA61CE` | Macintosh 128K | — |
| 64 KB | `28BA4E50` | Macintosh 512K | — |
| 128 KB | any | **Macintosh Plus**, Macintosh 512Ke | `plus`, `mac512ke` |
| 256 KB | `B2E362A8` | Macintosh SE | — |
| 256 KB | `B306E171` | Macintosh SE FDHD | — |
| 512 KB | `A49F9914` | Macintosh Classic | — |
| 256 KB | `9779D2C4`, `97851DB6`, or another Macintosh II dump | Macintosh II | — |
| 256 KB | `97221136` | **Macintosh IIx**, Macintosh II FDHD, IIcx, SE/30 | `iix`, `maciifdhd`, `iicx`, `se30` |
| 256 KB | `96CA3846` | Macintosh Portable | `portable` |
| 256 KB | `96645F9C` | PowerBook 100 | `pb100` |
| 512 KB | `4147DD77` | Macintosh IIfx | — |
| 512 KB | `368CADFE` | Macintosh IIci | — |
| 512 KB | `36B7FB6C` | Macintosh IIsi | — |
| 512 KB | `350EACF0` | Macintosh LC | — |
| 512 KB | `35C28F5F` or another otherwise unmatched 512 KB dump | Macintosh LC II | — |
| 512 KB | `3193670E` | Macintosh Classic II | — |
| 1 MB | `ECD99DC0` | Macintosh Color Classic | — |
| 1 MB | `EAF1678D` | Macintosh TV | — |
| 1 MB | `ECBBC41C`, `EC904829` | **Macintosh LC III**, LC III+ | `lc3`, `lc3plus` |
| 1 MB | `EDE66CBD` | **Macintosh LC 520**, LC 550, Color Classic II | `lc520`, `lc550`, `cclassic2` |
| 1 MB | `4957EB49` | **Macintosh IIvx**, IIvi | `iivx`, `iivi` |
| 1 MB | `FF7439EE` or another otherwise unmatched 1 MB dump | **Macintosh LC 475**, LC 575, Quadra 605 | `lc475`, `lc575`, `q605` |
| 1 MB | `F1A6F343`, `F1ACAD13` | **Macintosh Centris 650**, Centris 610, Quadra 610, Quadra 650, Quadra 800 | `c650`, `c610`, `q610`, `q650`, `q800` |
| 1 MB | `420DBFF3` | **Macintosh Quadra 700**, Quadra 900 | `q700`, `q900` |
| 1 MB | `3DC27823` | Macintosh Quadra 950 | — |
| 1 MB | `06684214`, `064DC91D` | **Macintosh Quadra 630**, LC/Performa 580 | `q630`, `lc580` |
| 1 MB | `ECFA989B` | **PowerBook Duo 230**, Duo 210, Duo 250 | `duo230`, `duo210`, `duo250` |
| 1 MB | `420DBFF3` | PowerBook 140 / 145 / 145B / 170 (Jaws, monochrome; explicit selection) | `pb140`, `pb145`, `pb145b`, `pb170` |
| 1 MB | `E33B2724` | **PowerBook 160** / 165 / 165c / 180 / 180c (25/33 MHz; 165c/180c color LCD) | `pb160`, `pb165`, `pb165c`, `pb180`, `pb180c` |
| 1 MB | `FDA22562` | PowerBook 150 (640×480 four-gray GSC, 68030) | `pb150` |
| 1 MB | `015621D7` | PowerBook Duo **280** / 280c (68LC040, grayscale / color) | `duo280`, `duo280c` |
| 1 MB | `0024D346` | PowerBook Duo 270c (640×480 color, 68882) | `duo270c` |

The LC 475, LC 575 and Quadra 605 profiles currently share the same emulated
25 MHz clock even though the LC 575 label identifies the real 33 MHz model.
The IIfx ROM is 32-bit dirty and is intended for System 7.6 or earlier.

### Additional firmware

Most machines can fall back to a higher-level controller model, but firmware
LLE requires user-provided dumps in these locations:

| Controller | Principal profiles | Preferred path |
|---|---|---|
| PIC1654S ADB transceiver | SE family, Classic, Mac II family, IIci, Centris/Quadra 610–800, Quadra 700 | `roms/adbmodem/342s0440-b.bin` |
| Egret 341S0850 | LC, LC II, Classic II | `roms/egret/341s0850.bin` |
| Egret 341S0851 | LC III family, IIvx/IIvi, Quadra 900/950 | `roms/egret/341s0851.bin` |
| Egret 344S0100 | IIsi | `roms/egret/344s0100.bin` |
| Cuda 341S0417 | Color Classic | `roms/cuda/341s0417.bin` |
| Cuda 341S0789 | Macintosh TV | `roms/cuda/341s0789.bin` |
| Cuda 341S0060 | LC 520 family, Quadra 630/LC 580 | `roms/cuda/341s0060.bin` |
| Cuda 341S0788 | LC 475/575 and Quadra 605 | `roms/cuda/341s0788.bin` |
| M50753 (required for PowerBook 160/165/165c/180/180c) | PowerBook 160, 165, 165c, 180, 180c | `roms/pmu/pb160.bin` |
| M50753 (required for Portable/PB100) | Macintosh Portable, PowerBook 100 | `roms/pmu/portable.bin` |
| M50753 (required for PowerBook 140/145/145B/170) | PowerBook 140/145/145B/170 | `roms/pmu/pb140.bin` |
| PG&E power manager | PowerBook Duo 210, 230, 250 | `roms/pge/pge_boot.bin` |
| Toby video card declaration ROM 342-0008-a | Macintosh II, IIx, IIcx, IIfx | `roms/342-0008-a.bin` |
| Display Card 8•24 declaration ROM 341-0868 (required to fit that card) | Macintosh II, II FDHD, IIx, IIcx | `roms/341-0868.bin` |

PowerBook 140/145/145B/160/165/165c/170/180/180c require the 6,144-byte M50753 firmware; use the path above
or `--firmware-override=pmu:lle:<path>`. These machines refuse to start without it.

Macintosh Portable and PowerBook 100 use the same 6,144-byte PMU firmware at
`roms/pmu/portable.bin` (or the same typed override). Their distinct 256 KB
ROMs select the profile automatically; the Machine menu also offers
`portable` and `pb100`. System 7.1 is the qualified startup volume. Battery
RAM and saved states have separate `.portable` / `.pb100` suffixes.

PowerBook 165c/180c additionally require the shared 32,768-byte video declaration ROM at
`roms/pbvideo/pb180c.bin` or `--firmware-override=pbvideo:lle:<path>`. Select
`--machine-profile=pb165c` or `--machine-profile=pb180c` with the shared
E33B2724 ROM; automatic detection selects PB160. The color LCD is 640×400 on
165c and 640×480 on 180c; a 13-inch RGB monitor can be attached as on the
PowerBook 160/165/180 (see [Controls and menus](#controls-and-menus)).

The SE/30 additionally uses `roms/se30/se30vrom.uk6` for its video declaration
ROM. The Duo firmware is required for the PMU handshake; without it, that
machine cannot complete its boot.

Without the Toby dump the Mac II, IIx, IIcx and IIfx run a synthetic
declaration ROM that describes the emulated card and nothing more: System 6
and System 7.0 boot on it, **System 7.5.5 stays on « Welcome to Macintosh »**.
The Peripherals window opens by itself in that case and says so; drop the
4 KB MAME dump at the path above (or point `POM68K_TOBY_DECL` at it) and
restart. POM68K emulates machines that existed, so the substitute is never
completed into firmware Apple did not ship. `assets.lock` records the hashes required by
strict product qualification; runtime fallback order and implementation
details are documented in [`DEV.md`](DEV.md) and the corresponding memory
classes.

### Downloading or importing ROMs

POM68K ships no ROM, but it knows every dump it can use: the ROM catalogue
(`src/RomCatalog.h`) names each machine ROM, controller firmware and
declaration ROM with its SHA-256, the machines that use it and what is lost
without it. From that list POM68K can fill your `roms/` folder in two ways:

- **Download what is missing.** Dumps come from POM68K's own archive on
  archive.org (`pom68k_firm`, one zip) and, for the 20 dumps it carries,
  from RetroBIOS (`github.com/Abdess/retrobios`) at a fixed commit. HTTPS
  goes through the system `curl` (present on macOS, Windows 10 and later and
  most Linux systems). The browser build cannot download.
- **Import what you already have.** Hand POM68K a dump under any file name,
  a folder, or a zip such as a MAME romset or a ROM collection; every file is
  recognised by its content, not its name, and installed under the name
  POM68K looks for. MAME's two-chip images of the 128K, 512K and Plus ROMs
  are recombined. For ZIP import, use a single archive with stored or
  DEFLATE-compressed members. Split archives, ZIP64 and encrypted members
  are unsupported.

Both live in the **ROM Status** window (**Machine → ROM Status…**). It
lists every dump with its state — *Verified*, *Shadowed* (another file is
found first), *Mismatch* (a file is there but is not the dump) or
*Missing* — what it is needed for, the machines that use it, and for a
missing one what you lose and where it can be downloaded from. **Download
missing for** *(this Mac)* or **Download all missing** fetch in the
background with a progress bar and **Cancel**; the result says how many
dumps came from each source and why the others failed. **Import…** takes a
file, a folder or a zip, and dropping ROM files, folders or zips on the
POM68K window imports them too (disk images dropped there still go to the
Disks window). A machine that is already running keeps the firmware it
started with: new dumps are used the next time a machine starts. ROMs are
Apple's copyrighted firmware; use only dumps you are entitled to use.

Either way, nothing is installed unless its size and SHA-256 are the
catalogue's. A file already at that place that is *not* the expected dump is
first copied to `roms-replaced/` next to `roms/`, and left in place if that
copy fails. Files are added to the `roms/` of the data directory described
above (never inside a macOS application bundle).

## Media and persistent files

POM68K accepts SCSI hard disks, writable HFS volumes, floppy images and SCSI
CD images. Common CD extensions are `.iso`, `.cdr`, `.cue` and `.bin`. A
`.toast` that declares 512-byte Apple blocks is a disk dump, not a CD — the
Disks window attaches it as a hard disk. Passing the literal `cdbay` as
additional media creates an empty, hot-swappable CD drive; the literal
`emptybay` leaves that SCSI id empty so the ids after it keep their place
(the Disks window writes it into the relaunch line for a bay emptied live).

**Disks…** creates a blank HFS volume in `hdv/work/` (name and size, then
**Create**). A fixed disk chosen there joins the bus at once; Classic Mac OS
only probes the bus at boot, so it appears on the desktop after
**Restart machine**, or through **Mount** when the guest agent runs. **Remove**
takes it off the bus at once when no volume is mounted on it.

**POM68K Disques**, the guest agent (`dev/scsiagent`, built with Retro68 and
shipped in every package as `share/POM68KDisques.bin`), mounts and unmounts
such disks on request. It has to sit in the startup disk's Startup Items
folder, and POM68K writes to your own disk image only when you ask: **Disks… →
Install guest agent** (or `--guest-agent=1`) copies it there and restarts the
machine. The `hdv/work/` clones POM68K makes of reference volumes get it
without asking; `POM68K_NO_AGENT_AUTOSTART=1` or `--guest-agent=0` prevents
that too. In another emulator or on a real Macintosh the agent finds nobody to
talk to and quits by itself.

**If "POM68K Disques" opens at startup on a disk used with POM68K 0.3.6 or
earlier:** those versions installed the agent into every startup disk, and that
copy stays open and reports errors elsewhere. Quit it (⌘Q), open the System
Folder, then Startup Items (« Ouverture au démarrage » on a French system), and
put `POM68KDisques` in the Trash. Nothing else on the disk was changed.

Bare HFS volumes are given an in-memory partition-map facade when a template
is available as `HD20SC.vhd`, `boot.vhd`, or through
`POM68K_SCSI_DDM_TEMPLATE=<path>`. [`tools/wrap_hfs.py`](tools/wrap_hfs.py)
can make that wrapping permanent.

Floppy changes are saved on eject, replacement and exit using an atomic
replacement. If saving fails during eject or replacement, the disk stays
mounted. Check free space and write permissions, then retry before quitting.
DiskCopy 4.2 checksums are regenerated. DiskCopy data and tags must account
for the entire file. DART imports support Macintosh 400K,
800K and 1.44 MB images with stored, RLE or LZH chunks. Writes retain DART
using fast-mode stored chunks and preserve GCR tags. Resource-fork metadata
and its checksums are not imported or regenerated. Use `POM68K_FLOPPY_RO=1` to prevent
write-back. **Disks…** exposes the floppy mechanisms connected by the
selected profile; each can be inserted or ejected live. A second row is
available only where the profile connects drive B; the LC family has no
external floppy port. The SE and SE FDHD can also be fitted with their
optional second internal drive: the Disks window stages it for the next boot,
as do `--se-second-floppy=1` and `POM68K_SE_SECOND_FLOPPY=1`.
`storageCapabilities()` in `src/MachineCatalog.h`
defines those connections and the 400K/800K/SuperDrive capability. The
PowerBook Duos have no floppy mechanism. SCSI images passed explicitly are
writable. Repository fixtures under `hdv/ref/` remain immutable: the GUI
creates its working copy under `hdv/work/`. Floppies under `disks35/ref/`
follow the same rule with `disks35/work/` — the two 400 K System floppies
the Macintosh 128K and 512K boot are pinned there by `assets.lock`.

MOOF imports Macintosh 400K/800K/1.44 MB bitstreams and flux tracks directly,
with their track timing, phase and write-protection flag. Tracks survive seeks,
head changes, reset and save states. Native writes are persisted as MOOF on a
125 ns bit grid, preserving metadata and avoiding sector reconstruction;
exports can be substantially larger than the original capture. This format
support does not qualify every copy-protected program. The read amplifier
models weak/unformatted regions without changing the stored magnetic data;
its noise distribution is approximate. On boards using a SCSI startup argument,
`POM68K_FLOPPY=<image.moof>` selects the startup floppy; the disk picker also
accepts `.moof` in either connected floppy bay.

The original mixed bit/flux **Oids v1.4** capture has an application regression
on the Plus: Finder launch, galaxy loading, thrust input and fresh-machine
save-state replay. This qualifies that exact capture and scenario, not all
copy-protection schemes. The game image remains user-provided and is never
modified or included in the repository.

PRAM is stored beside the boot volume as `<disk>.<profile>.pram`. Save states
use `<disk>.<profile>.pomss`. Save and restore requests run in click order,
each using the file selected when you clicked. If a restore fails, the
machine keeps its current state and a later queued save still runs.
Incompatible profile, ROM or RAM configurations are refused without
modifying the running machine. The current format is
v45: the CPU travels through Moira's own serializer, including the 68020/68030
cache contents and the translation caches of both MMUs (the 68040's caches are
not emulated by this core). Any other format is refused, including the v28
states written by POM68K 0.3.5. A state saved with another FPU option of the
same model loads into the session's configuration; another CPU model is
refused. A state also records its
hard disks' content: restoring it rewinds a writable SCSI or IDE image to that
content, even after quitting, using the `<image>.pomundo` journal kept beside
the image. If the image changed in a way the journal cannot undo (edited
outside POM68K, journal deleted, or older than the journal's 256 MB history),
the restore is refused and says which disk. Deleting a `.pomundo` is safe; it
only makes states saved before that point unrestorable once the disk changes.

To turn a host directory into one or more writable classic-HFS volumes:

```bash
python3 -m venv .venv-tools
.venv-tools/bin/pip install machfs   # the venv links the system python3:
                                    # recreate it after a Python upgrade
.venv-tools/bin/python tools/dir2hfs.py input hdv/INPUT
./build/POM68K roms/quadra605.rom hdv/MacOS-8.1-boot.vhd hdv/INPUT.vhd
```

MacBinary files are decoded into native forks, zip archives are expanded, and
large inputs are split at 1,900 MB by default. Run
`tools/dir2hfs.py --help` for filtering and format options.

## Controls and menus

- **Mouse:** hover the Macintosh screen to control it. A left or right drag
  started there continues until you release the button, even beyond the edge.
  Moving across the host desktop between visits won't move the Mac pointer.
  Middle click, `Ctrl+Alt+G`, or `Delete` toggles full mouse capture in windowed
  mode. You can release capture anywhere. This releases both buttons on the
  Mac even if you are still holding them. The menu bar shows when the mouse
  is captured and reminds you that `Delete` releases it.
- **Keyboard:** host menus and text fields take keyboard focus while open.
  After you close a menu or leave a field, press any held keys again
  to send them to the Mac. Both Command keys (Super on other hosts)
  send Mac Command. On macOS, Control stays separate from Command.
  The compact keyboard has no Control key.
- **Machine:** **Set Up a Macintosh…** guides model, ROM and system-media
  selection. Search the grouped model list by name or family, then choose
  your ROM and startup disk. **ROM Status…** shows which ROMs and firmware
  dumps are present and downloads or imports the missing ones. The menu also offers restart, pause, fast-forward,
  save or restore state, **Type text...**, input recording, the **Session**
  submenu and drive sounds. On a PowerBook Duo it also offers **Close lid** /
  **Open lid**: closing the lid lets Mac OS put the Duo to sleep, and, as on
  the real machine, a key (not opening the lid) wakes it — the Dashboard
  shows *Asleep - press a key to wake* meanwhile. The lid position is part
  of a saved state. **Change machine**
  lists every profile by board family (a profile whose ROM is absent stays
  greyed) and relaunches the emulator.
- **PowerBook 160/165/180 and 165c/180c external display:** the Dashboard
  offers a 13-inch RGB monitor (640×480, 256 colors). Changing the monitor
  restarts the Mac. RGB appears below a 400-line LCD or beside the 180c LCD;
  the selection survives saved
  states and session files. Use `POM68K_MONITOR=640` to attach it at startup
  (`0` keeps the LCD alone).
- **Display Card 8•24 (Mac II, II FDHD, IIx, IIcx):** `POM68K_VIDEO_CARD=8-24`
  fits Apple's Display Card 8•24 in slot 9 instead of the Macintosh II Video
  Card (`toby`, the default). `POM68K_MONITOR` chooses its colour monitor by
  width: `512` (12-inch RGB), `640` (Hi-Res, the default), `832` (16-inch)
  or `1152` (21-inch). Choose 256 colours in the Monitors control panel; it
  survives restarts. The card needs its 32 KB declaration ROM at the path
  above and refuses to start without it. Millions of colours need 32-bit
  addressing and are not qualified; the monochrome Portrait and Two-Page
  displays are not offered. Session files carry the choice as `video-card`.
- **Portable / PowerBook 100 sleep:** choose **Special > Sleep** in the
  guest Finder and confirm its network warning. Press a key to wake; saved
  states can also preserve a sleeping machine.
- **Peripherals:** disks, networking, host serial ports and controller
  firmware. **Disks** chooses the boot
  volume, secondary SCSI disks, floppies and CDs (changes to the boot bus
  relaunch the machine). **Network** toggles the built-in AppleTalk services
  and the Ethernet card's cable live, edits the services' identity live (AFP
  server and volume names, shared folder, printer name, spool folder, MacIP
  gateway and DNS, with a button that reveals each folder on the host), and
  chooses the DaynaPort card itself (none, or SCSI ID 2-6) for the next boot.
  With a card attached, **Capture PCAP** records both Ethernet directions;
  enter a new output filename in an existing folder, then start/stop capture.
  **LLE / HLE controllers** shows each controller's provenance and stages
  firmware or fallback policy. **Abstraction levels** lists the emulated
  components with their abstraction class (pure LLE, simplified LLE, HLE
  replacement, HLE hack, host convenience) and what the running session
  actually uses.
  The network window puts file sharing and its folder first; printing,
  MacIP, activity counters and protocol diagnostics expand on demand.
  The disk window keeps the boot disk and restart controls above the media
  list. **Pending restart** identifies staged changes; **Cancel**
  discards them. **Add image...** opens a folder browser for images outside
  the scanned folders; a path can also be entered there, or an image can be
  dropped onto the Disk Library. The added image then appears in drive pickers.
  Network service settings apply immediately through
  **Apply**, with the interrupted connections explained beside the button.
- **CPU:** measured speed relative to the emulated machine, the choice
  between the interpreter and the accelerated engine (greyed on 68000 and
  68020 machines, which run the interpreter only), and the engine statistics
  window.
- **Windows:** show or hide every secondary window — the **Dashboard**
  (CPU status lines plus the same run controls as buttons), the disk library,
  the network and controller windows, the engine statistics, the serial
  ports, text typing and the **Debugger** — and reset the
  docked layout. The Macintosh screen is centered in its pane; the Disk
  Library gets the space left above a compact Dashboard by default.

- **Display:** **Kiosk mode** (`Ctrl+Alt+F`, the twin of `Ctrl+Alt+G`) — exclusive full screen on the
  primary monitor, no menu bar, no window. The mouse stays captured until
  you leave kiosk mode with `Ctrl+Alt+F`. To quit the application in kiosk
  mode, press `Alt+F4` or hold `Ctrl+Shift+Q` for 0.7 seconds. **CRT effects** —
  the glass of an old monitor in front of the pixels: barrel geometry,
  scanlines, shadow mask, phosphor persistence, with the presets *Light*,
  *Arcade* and *Phosphor* and every slider live in **CRT settings**. Both
  start from the command line too: `POM68K_KIOSK=1` and
  `POM68K_CRT=light|arcade|phosphor`. If the shader cannot compile you
  simply get the raw screen. Sessions save the selected preset or `off`
  when effects are disabled. Custom slider values are not saved.

The right edge of the menu bar reads live: the LLE qualification badge when a
strict session asked for one, the speed ratio, and the mouse-capture reminder.

Fast-forward is intentionally disabled at startup. It can execute up to eight
guest frames per host frame, but it also advances the guest clock between
physical clicks and can make double-clicking unreliable.

## CPU engines and JIT policy

The Moira interpreter is the reference for conformance. The accelerated
engine is being rebuilt on Dirk Hoffmann's core one stage at a time
([`src/jit/POM68K_JIT.md`](src/jit/POM68K_JIT.md), `TODO.md`), and runs a CPU
family by default only where a backend measured faster than the interpreter
and that family's gates are green under it. Today that is the 68040 and the
68030.

| Guest | Default engine | `auto` backend when the JIT runs | Also selectable |
|---|---|---|---|
| 68000 / 68020 | interpreter | none: the engine does not execute these families | — |
| 68030 | JIT on AArch64 and x86-64 builds, interpreter elsewhere | `native030` on AArch64 and x86-64, `threaded` elsewhere (slower than the interpreter) | `threaded` |
| 68040 | JIT | `native040` on AArch64 and x86-64, `direct040` elsewhere | `direct040`; `threaded` |

`direct040` executes the 68040 instructions it knows directly against the
interpreter's state, with the interpreter's cycle accounting, and hands every
other instruction to Moira. `native040` compiles the runs of instructions
`direct040` executes to host code. On the Quadra 605 bench, in the release
configuration, `native040` takes 68 % less time than `direct040` over 3 000
frames and 40 % less over 8 000 on the x86-64 host (22 December 2026), and
took 66 % and 36 % less on the M4 (24 December 2026; 17 % less again over
8 000 frames since 29 December); it is `auto`'s
choice since 25 December 2026. The Universal macOS package has it since
29 December 2026, and Windows builds since 30 December (the 0.3.7 package
does not). `threaded` is the portable floor, always compiled in.

`native030` does the same for the 68030, its instruction and data caches
included. On an M4 it took 15 to 47 % less time than the interpreter,
depending on the Macintosh and the length of the run (nine boards, 28 December
2026), and on the LC II bench takes 60 to 67 % less since 29 December. It is
`auto`'s choice on x86-64 too since 30 December 2026, Windows builds included
(the 0.3.7 packages have it on request there, and not on Windows).

POM68K 0.3.5 ran 68030 and 68040 guests through native `a64` (AArch64) and
`x64` (x86-64) code generators written for the previous CPU core, and
`threaded` on Windows. Those generators are not part of this release: an
explicit `POM68K_JIT_BACKEND=a64` or `x64` prints a warning and falls back to
`auto`.

Useful overrides:

```bash
POM68K_CPU_ENGINE=interp ./build/POM68K
POM68K_CPU_ENGINE=jit POM68K_JIT_BACKEND=auto ./build/POM68K
POM68K_CPU_ENGINE=jit POM68K_JIT_BACKEND=threaded ./build/POM68K
POM68K_CPU_ENGINE=jit POM68K_JIT_BACKEND=native040 ./build/POM68K
```

The detailed design, measurements and diagnostic knobs live in
[`src/jit/POM68K_JIT.md`](src/jit/POM68K_JIT.md). The **CPU** menu switches
between the interpreter and the accelerated engine without changing emulated
timing; the backend is chosen at startup.

## AppleTalk and host file exchange

The in-process AppleTalk stack is enabled by default and requires neither root
nor an external router. Open **Peripherals → Network** to inspect the node,
queues and services.

- **AppleShare:** exports `AppleShare/` as an AFP volume. In the guest, use
  Chooser → AppleShare and log in as Guest. Override the host directory with
  `POM68K_SHARE_DIR=/path`, or edit it in the window.
- **LaserWriter:** sends PostScript to a CUPS queue — the default, or one
  chosen in the window — and otherwise stores `.ps` files under `run/print`.
  The Mac's print dialog shows the queue's live CUPS status, and a queue
  that refuses jobs reads as a busy printer.

Server name, volume name, shared folder, printer name, spool folder, MacIP
gateway and DNS are edited live in **Peripherals → Network: AppleTalk / Ethernet**; applying
restarts the service concerned, which drops its current sessions. The same
values are accepted on the command line as `--atalk-<key>=<value>` (`share`,
`server`, `volume`, `printer`, `spool`, `queue`, `print-options`, `gateway`,
`dns`, `ethertalk`). The printer's destination (`queue`: empty for the CUPS default,
`#file` for the spool folder only, or a queue name) and its `lp -o` options
change live without restarting the printer.
- **MacIP:** proxies guest TCP/IP through a user-mode NAT. Classic Mac systems
  generally support plain HTTP, not modern TLS.

`POM68K_APPLETALK=0` disables the complete built-in stack.
`POM68K_LTOUDP=1` also joins the SCC printer port to the Mini vMac/TashRouter
UDP multicast cable at `239.192.76.84:1954` for communication with other
emulators or LocalTalk bridges.

Protocol, tracing and external netatalk/TashRouter setup are documented in
[`docs/APPLETALK.md`](docs/APPLETALK.md) and
[`tools/netatalk2/README.md`](tools/netatalk2/README.md).

## Host serial ports

Either asynchronous SCC port can be exposed as a raw PTY (macOS and Linux),
as a TCP server bound to loopback (every desktop host, Windows included), or
as the built-in terminal of **Peripherals → Serial ports...**:

```sh
POM68K_SERIAL_MODEM=pty ./build/POM68K
POM68K_SERIAL_MODEM=tcp:6502 ./build/POM68K
POM68K_SERIAL_MODEM=terminal ./build/POM68K
POM68K_APPLETALK=0 POM68K_SERIAL_PRINTER=pty ./build/POM68K
```

The **Serial ports** window shows each port's endpoint, its connection, the
byte counters and a terminal. On a `pty`/`tcp` port the terminal only
watches the traffic. On a `terminal` port, **Send** or Enter queues the
whole line for the guest, including a carriage return when **CR** is
checked. If the line will not fit, the field keeps your text and no bytes
from that line are queued. Retry after the guest has read some input.
**Clear history** clears the log and its overflow notice. Pending input
and port counters are preserved. A session file carries the port choice
(`serial-modem = terminal`).

The process prints the created PTY slave path or `127.0.0.1:<port>` endpoint;
`tcp:0` asks the OS for a free port. The printer port is SCC channel B, also
used by LocalTalk, so its serial endpoint is accepted only when built-in
AppleTalk is disabled and LToUDP is not requested. The modem port (channel A)
is independent. Host I/O is non-blocking, outgoing bytes follow the baud rate
programmed by the guest, and incoming bursts wait behind the SCC's three-byte
FIFO instead of being silently truncated.

## Build and test

The source build requires:

- CMake 3.16 or newer;
- a C++20 compiler;
- GLFW 3.3 and OpenGL for the GUI target;
- Git and network access for `setup_imgui.sh` to fetch Dear ImGui.

Without `imgui/`, CMake still builds the headless core and tests but does not
declare the `POM68K` GUI target.

Common verification tiers are:

```bash
ctest --test-dir build -L asset-none --output-on-failure
ctest --test-dir build -L smoke --output-on-failure
ctest --test-dir build -L jit-fast --output-on-failure
ctest --test-dir build -L etalon-core --output-on-failure
```

Some gates require private ROM, firmware or reference-disk assets and
soft-skip when those assets are absent. [`STATUS.md`](STATUS.md) is generated
from the configured manifests and owns the current gate totals, host split and
recorded execution census. `assets.lock` is checked with:

```bash
python3 tools/verify_assets.py
python3 tools/verify_assets.py --strict   # require the complete private set
```

Profile-guided optimization is optional. On the recorded Quadra 605 workload
it reduced interpreter time by 33% and JIT time by 18% without changing the
emulated state; those figures were measured on the previous CPU core and its
JIT, and have not been re-measured on the current one:

```bash
tools/pgo_train.sh build-pgo
cmake --build build-pgo --parallel 4
```

For a native Raspberry Pi build, the helper selects Cortex-A53, A72 or A76
from the board model and sizes parallelism to available memory:

```bash
packaging/raspberry/build_native_pi.sh --pgo
sudo packaging/raspberry/build_native_pi.sh --pgo --install
```

Two small headless utilities are also available:

```bash
./build/demo_screenshot --frames 60 --out shot.ppm
./build/cpu_smoke
```

## Strict AArch64 LLE mode

`--lle-aarch64` requests a qualified all-LLE AArch64 session. It forces the
JIT engine (with the `auto` backend), validates the required firmware by size
and SHA-256 before opening the session, and refuses any qualified claim as
soon as an HLE fallback activates. Save states record that provenance.

> **Not usable in 0.3.6 and 0.3.7.** The qualification still requires the native
> AArch64 code generator of POM68K 0.3.5, which is not part of this release,
> so every `--lle-aarch64` and `--lle-aarch64-check` session is currently
> refused with status 2.

```bash
./build/POM68K --lle-aarch64-check roms/quadra605.rom
./build/POM68K --lle-aarch64 roms/quadra605.rom hdv/MacOS-8.1-boot.vhd
```

`--lle-aarch64-check` performs only the preflight. A missing native backend,
firmware dump, qualified 68040 profile, or a forced HLE fallback exits with status 2
and a `REJECTED` diagnostic. See
[`docs/LLE_VS_HLE.md`](docs/LLE_VS_HLE.md) for the qualification contract and
supported platform/firmware combinations.

## Project documentation

| Document | Purpose |
|---|---|
| [`README.md`](README.md) | User setup, ROMs, media, controls and build entry points |
| [`STATUS.md`](STATUS.md) | Generated test registry and recorded runs |
| [`DEV.md`](DEV.md) | Architecture, platform internals and the complete environment-knob catalogue |
| [`TODO.md`](TODO.md) | Open work only |
| [`CHANGELOG.md`](CHANGELOG.md) | Dated engineering history, corrections and measurements |
| [`src/jit/POM68K_JIT.md`](src/jit/POM68K_JIT.md) | JIT design, conformance evidence and performance journal |
| [`docs/`](docs/) | Subsystem research and implementation notes |

POM68K is a sibling of POMIIGS, sharing its architecture and conventions.

## License

POM68K is distributed under GPLv3; see [`LICENSE`](LICENSE). Moira is MIT
licensed, and so are the fork's 68000–68040 additions, the JIT (`src/jit/`)
and the CPU/JIT gates exported with them ([`LICENSE-MIT`](LICENSE-MIT));
Dear ImGui is MIT licensed and fetched rather than vendored.
