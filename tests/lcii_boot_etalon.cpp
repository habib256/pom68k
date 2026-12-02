// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// O6.8 gate: boot the real Mac LC II ROM to the Finder desktop off a
// SCSI hard-disk image, exercising the whole V8 machine — 68030+PMMU
// (24-bit map through Apple's MMU tables), Egret HLE (reset release,
// RTC/PRAM, ReadXPram), V8 RAM controller + overlay, pseudo-VIA IRQs,
// ASC boot beep, SCSI pseudo-DMA with the IRQ-latch end-of-transfer,
// SWIM probe, Ariel video. The standard gate fits a 68882; its nofpu
// variant proves that the ROM detects an empty socket and uses SANE.
//
// Soft-skips unless both the LC II ROM (docs/512KB ROMs/...) and a
// bootable System image (hdv/boot.vhd) are present. The ROM's boot scan
// only loads a driver whose DDM ddType is $6A ($A07264); the etalon
// adds that entry to an in-memory copy of the disk before attaching it,
// the same fixup tools/wrap_hfs.py bakes into an image.
//
// Finder signature at 512×384×1bpp: a mostly-white menu bar with black
// glyphs across the top, a 50%-gray dithered desktop below it, and a
// non-trivial SCSI command count (the volume was read, not just probed).
// Exit 0 = pass / soft-skip, 1 = fail.

#include "AssetFingerprint.h"
#include "PixelPin.h"
#include "AgentBootProbe.h"
#include "CacheInhibitProbe.h"
#include "DaynaBootProbe.h"
#include "V8Memory.h"
#include "V8Video.h"
#include "Cpu030.h"
#include "JitTestConfig.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static std::string find(const char* rel) {
    return testasset::find(rel);
}

// Ensure the DDM ('ER' at block 0) carries a driver descriptor whose
// ddType is $6A — the LC II ROM's boot scan ($A07264) only loads that
// one, and disk images made by other tools usually carry type $0001.
// Non-destructive: patches the in-memory image only.
static void ensureBootDriverType(std::vector<uint8_t>& img) {
    if (img.size() < 512 || img[0] != 'E' || img[1] != 'R') return;
    int count = (img[0x10] << 8) | img[0x11];        // sbDrvrCount
    for (int i = 0; i < count && 0x12 + i * 8 + 8 <= 512; i++) {
        int e = 0x12 + i * 8;
        if (((img[e + 6] << 8) | img[e + 7]) == 0x6A) return;   // already there
    }
    // Append a driver entry mirroring entry 0 but with ddType $6A.
    if (count >= 1 && 0x12 + count * 8 + 8 <= 512) {
        int src = 0x12, dst = 0x12 + count * 8;
        for (int k = 0; k < 8; k++) img[dst + k] = img[src + k];
        img[dst + 6] = 0x00; img[dst + 7] = 0x6A;    // ddType = $6A
        img[0x10] = uint8_t((count + 1) >> 8);
        img[0x11] = uint8_t(count + 1);
    }
}

int main() {
    std::string rom = find("roms/512KB ROMs/1992-03 - 35C28F5F - Mac LC II.ROM");
    if (rom.empty()) rom = find("docs/512KB ROMs/1992-03 - 35C28F5F - Mac LC II.ROM");
    // A System disk the machine boots to the Finder. boot.vhd (volume
    // "MacPack") is the reference; another volume is passed explicitly
    // through POM68K_BEYOND_IMG, never picked up under a special name.
    // MacPack IS this gate's calibration (the boot signature and every
    // click target were measured on it, and GISTPERSO's desktop pattern
    // reads 0.75 where the thresholds expect a plain desktop): no silent
    // fallback onto a foreign-signature volume — soft-skip instead, and
    // POM68K_BEYOND_IMG stays the explicit override for other images.
    std::string img = testasset::overrideImage();   // POM68K_BEYOND_IMG, as promised above
    if (img.empty()) img = find("hdv/boot.vhd");
    if (rom.empty() || img.empty()) {
        std::printf("SKIP: needs the 512 KB LC II ROM + a bootable hdv/ image\n");
        return 0;
    }
    testasset::report({ rom, img });

    std::ifstream in(rom, std::ios::binary);
    std::vector<uint8_t> romData((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
    if (romData.size() != V8Memory::kRomSize) {
        std::fprintf(stderr, "FAIL: ROM is %zu bytes, want 512 KB\n", romData.size());
        return 1;
    }

    V8Memory mem(daynaboot::config());
    if (!mem.loadRom(romData)) { std::fprintf(stderr, "FAIL: bad ROM\n"); return 1; }
    const jit::ResolvedConfig jitConfig = testjit::resolveFromEnvironment();
    // The same socket choice as the product: no guest RAM/ROM edits.
    const bool withFpu = std::getenv("POM68K_NOFPU") == nullptr;
    Cpu030 cpu(mem, jitConfig, pom68k::defaultCoreConfig().cpu,
               withFpu, false);
    if (!withFpu) std::printf("cpu: 68030 without the 68882 (POM68K_NOFPU)\n");
    mem.setCpu(&cpu);
    cpu.hardReset();
    if (!mem.attachScsi(img)) { std::fprintf(stderr, "FAIL: bad disk image\n"); return 1; }
    if (!agentboot::install(mem)) return 1;
    if (!cimap::prepare(mem)) return 1;
    ensureBootDriverType(mem.scsiDisk().image());

    // Egret holds the CPU at power-on; release it, then run enough
    // machine time to complete POST + System load to the Finder. The
    // cold-boot full-RAM burn-in dominates; the Finder is up and stable
    // by ~4.2e9 cycles in tracing (an idle-screen dim blanks it later,
    // so sample inside that window rather than running longer).
    while (mem.cpuHeld()) mem.tick(1000);
    const int64_t kFrame = 640 * 407;        // 60.15 Hz @ 15.6672 MHz
    const long kFrames = 16000;              // ≈4.17e9 cycles
    // POM68K_LCII_CLRFPU=1 (investigation knob, TODO § Fidélité): hold
    // HwCfgFlags bit 12 — hwCbFPU, BASILISK_ROM_NOTES § 8.9 — clear once the
    // ROM has stored it. The System tests exactly that bit at $CAB2 before
    // the FPU instruction at $CAC8, so with it clear a bare 68030 reaches the
    // Finder (proof, 2026-09-17). This is a guest-memory poke, NOT modelled
    // hardware: it names the single bit the bare machine turns on, it is not
    // a fix, and nothing in the product does it.
    const bool clrFpu = std::getenv("POM68K_LCII_CLRFPU") != nullptr;
    for (long f = 0; f < kFrames && !cpu.isHalted(); f++) {
        if (clrFpu) {
            // Only once the ROM has actually stored HwCfgFlags (the observed
            // $FC00); touching $B22 earlier clobbers low memory mid-init.
            const uint32_t w = uint32_t(mem.peek8(0x0B22)) << 8 | mem.peek8(0x0B23);
            if (w == 0xFC00) mem.write8(0x0B22, 0xEC);   // clear bit 12 only
        }
        cpu.runCycles(kFrame);
    }

    if (cpu.isHalted()) { std::fprintf(stderr, "FAIL: CPU halted (double fault)\n"); return 1; }

    V8Video video(mem);
    std::vector<uint32_t> fb;
    video.decode(fb);                        // 512×384, 00RRGGBB (1bpp: black/white)
    const int W = 512;
    auto blackRatio = [&](int x0, int x1, int y0, int y1) {
        long black = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                if ((fb[y * W + x] & 0xFF) < 0x80) black++;
        return double(black) / (double(x1 - x0) * (y1 - y0));
    };
    // Full-width menu bar: mostly white with black menu-title glyphs.
    double menuBar = blackRatio(0, W, 2, 16);
    // Desktop 50% gray dither, sampled to the right of any open window
    // (the top-right corner is always bare desktop on a fresh boot).
    double desktop = blackRatio(400, W, 40, 340);

    std::printf("menu bar black %.2f (want <0.30), desktop %.2f (want 0.35-0.65), "
                "SCSI commands %ld\n", menuBar, desktop, mem.scsi().commands);
    // POM68K_LCII_BOOT_PPM=<path>: the final screen as a PGM, for the eye —
    // what a bare 68030 shows instead of the Finder (2026-09-16).
    if (const char* ppm = std::getenv("POM68K_LCII_BOOT_PPM")) {
        std::ofstream out(ppm, std::ios::binary);
        out << "P5\n" << W << " " << 384 << "\n255\n";
        for (int y = 0; y < 384; y++)
            for (int x = 0; x < W; x++) out.put(char(fb[y * W + x] & 0xFF));
        std::printf("screen: %s\n", ppm);
    }

    // …and the same screen pinned by its PIXELS. The ratios above say
    // "this looks like a Finder"; they would not notice a wrong font, a
    // shifted icon or a scrambled CLUT, because none of those move an
    // average (tests/PixelPin.h, jalon 4).
    const pixelpin::Result pin = pixelpin::settleAndHash(
        [&](std::vector<uint32_t>& out) { video.decode(out); },
        [&](long frames) {
            for (long f = 0; f < frames && !cpu.isHalted(); f++)
                cpu.runCycles(kFrame);
        },
        [&] { return mem.scsi().commands; },
        W, 384, /*menuRows=*/20);
    const bool pinOk = pixelpin::check(withFpu ? "lcii_boot_etalon"
                                              : "lcii_boot_etalon/nofpu", pin);
    const unsigned hwCfg = unsigned(mem.peek8(0xB22)) << 8 | mem.peek8(0xB23);
    const bool socketOk = ((hwCfg & 0x1000) != 0) == withFpu;
    std::printf("FPU socket: %s, ROM HWCfgFlags=$%04X (%s)\n",
                withFpu ? "68882" : "empty", hwCfg, socketOk ? "matches" : "WRONG");

    bool ok = menuBar < 0.30 && desktop > 0.35 && desktop < 0.65
           && mem.scsi().commands > 50 && pinOk && socketOk && !cpu.isHalted();
    if (!ok) {
        // The UniversalInfo hwCfgWord copies the ROM left in RAM: $CC00
        // (bit 12 clear, no FPU) or $DC00 (FPU fitted), both followed by
        // $530D — the q605_barefpu_boot_etalon diagnostic, for the bare
        // 68030 question (TODO § Fidélité, « SANE sans FPU »).
        int stale = 0, clean = 0;
        for (uint32_t a = 0; a + 4 <= (4u << 20); a += 4) {
            const uint32_t v = uint32_t(mem.peek8(a)) << 24 | uint32_t(mem.peek8(a + 1)) << 16 |
                               uint32_t(mem.peek8(a + 2)) << 8 | mem.peek8(a + 3);
            if (v == 0xDC00530Du || v == 0xDD00530Du) stale++;
            if (v == 0xCC00530Du || v == 0xCD00530Du) clean++;
        }
        const unsigned hwCfgFlags = unsigned(mem.peek8(0xB22)) << 8 | mem.peek8(0xB23);
        std::printf("hwCfgWord copies in RAM: FPU-fitted %d, no-FPU %d; HWCfgFlags($B22)=$%04X "
                    "(bit 12 = FPU fitted) pc=$%08X\n", stale, clean, hwCfgFlags, cpu.getPC());
    }
    ok = daynaboot::check(mem, ok);
    ok = agentboot::check(mem, cpu, kFrame, ok);
    ok = cimap::check(mem, cpu, kFrame, ok);
    std::printf("%s\n", ok ? "PASSED — booted to the Finder" : "FAILED");
    return ok ? 0 : 1;
}
