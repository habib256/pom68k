// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Phase C gate: the Macintosh Classic II boots to the Finder on the
// EAGLE gate array — MAME maclc.cpp:565-592: the LC II board with the
// V8 swapped for its mono derivative (built-in 512×342 1bpp scanned out
// of MAIN RAM at $1F9A80, no monitor sense, PA id $92, no PDS) plus the
// genuine ROM bug MAME patches (bad boxflag table JMP → RTS,
// maclc.cpp:614-630 — V8Memory::loadRom applies the same fill). The ADB
// path is the Egret firmware LLE (default since 2026-07-24). Soft-skips
// without the 3193670E ROM or a bootable hdv/ image.

#include "AgentBootProbe.h"
#include "CacheInhibitProbe.h"
#include "AssetFingerprint.h"
#include "V8Memory.h"
#include "V8Video.h"
#include "Cpu030.h"
#include "PixelPin.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static std::string find(const char* rel) {
    return testasset::find(rel);
}

// Same DDM ddType $6A fixup as lcii_boot_etalon.
static void ensureBootDriverType(std::vector<uint8_t>& img) {
    if (img.size() < 512 || img[0] != 'E' || img[1] != 'R') return;
    int count = (img[0x10] << 8) | img[0x11];
    for (int i = 0; i < count && 0x12 + i * 8 + 8 <= 512; i++) {
        int e = 0x12 + i * 8;
        if (((img[e + 6] << 8) | img[e + 7]) == 0x6A) return;
    }
    if (count >= 1 && 0x12 + count * 8 + 8 <= 512) {
        int src = 0x12, dst = 0x12 + count * 8;
        for (int k = 0; k < 8; k++) img[dst + k] = img[src + k];
        img[dst + 6] = 0x00; img[dst + 7] = 0x6A;
        img[0x10] = uint8_t((count + 1) >> 8);
        img[0x11] = uint8_t(count + 1);
    }
}

int main() {
    std::string rom = find("roms/512KB ROMs/1991-10 - 3193670E - Classic II.ROM");
    // The SMALL clean reference for this 1bpp signature family: the plain
    // grey System 7.5 desktop. GISTPERSO's desktop pattern reads ~0.93
    // here and rejects a live Finder (measured 2026-09-02), so it is NOT
    // in this chain; MacPack stays as the compatible last resort.
    std::string img = find("hdv/System 7.5 HD.dsk");
    if (img.empty()) img = find("hdv/boot.vhd");
    if (rom.empty() || img.empty()) {
        std::printf("SKIP: needs the 512 KB Classic II ROM + a bootable hdv/ image\n");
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

    V8Memory mem(pom68k::defaultCoreConfig(), 0xA00000,
                 V8Memory::Model::ClassicII);
    if (!mem.loadRom(romData)) { std::fprintf(stderr, "FAIL: bad ROM\n"); return 1; }
    std::printf("ADB: %s\n", mem.egretLleActive() ? "Egret firmware LLE" : "HLE");
    Cpu030 cpu(mem, jit::defaultResolvedConfig(),
               pom68k::defaultCoreConfig().cpu, /*withFpu=*/true);
    mem.setCpu(&cpu);
    cpu.hardReset();
    if (!mem.attachScsi(img)) { std::fprintf(stderr, "FAIL: bad disk image\n"); return 1; }
    if (!agentboot::install(mem)) return 1;
    if (!cimap::prepare(mem)) return 1;
    ensureBootDriverType(mem.scsiDisk().image());

    while (mem.cpuHeld()) mem.tick(1000);
    const int64_t kFrame = 640 * 407;        // 60.15 Hz @ 15.6672 MHz
    const long kFrames = 16000;              // ≈4.17e9 cycles
    for (long f = 0; f < kFrames && !cpu.isHalted(); f++)
        cpu.runCycles(kFrame);

    if (cpu.isHalted()) { std::fprintf(stderr, "FAIL: CPU halted (double fault)\n"); return 1; }

    V8Video video(mem);
    std::vector<uint32_t> fb;
    video.decode(fb);                        // Eagle: fixed 512×342 B&W
    const int W = 512;
    auto blackRatio = [&](int x0, int x1, int y0, int y1) {
        long black = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++)
                if ((fb[y * W + x] & 0xFF) < 0x80) black++;
        return double(black) / (double(x1 - x0) * (y1 - y0));
    };
    double menuBar = blackRatio(0, W, 2, 16);
    double desktop = blackRatio(400, W, 40, 300);   // 342-line screen

    std::printf("menu bar black %.2f (want <0.30), desktop %.2f (want 0.35-0.65), "
                "SCSI commands %ld\n", menuBar, desktop, mem.scsi().commands);

    bool ok = menuBar < 0.30 && desktop > 0.35 && desktop < 0.65
           && mem.scsi().commands > 50;
    // …and the same screen pinned by its PIXELS (tests/PixelPin.h).
    const pixelpin::Result pin = pixelpin::settleAndHash(
        [&](std::vector<uint32_t>& out) { video.decode(out); },
        [&](long frames) {
            for (long f = 0; f < frames && !cpu.isHalted(); f++)
                cpu.runCycles(kFrame);
        },
        [&] { return mem.scsi().commands; },
        W, 342, /*menuRows=*/20);
    ok = pixelpin::check("classic2_boot_etalon", pin) && ok;
    std::printf("%s\n", ok ? "PASSED — Classic II (Eagle) booted to the Finder"
                           : "FAILED");
    ok = agentboot::check(mem, cpu, kFrame, ok);
    ok = cimap::check(mem, cpu, kFrame, ok);
    return ok ? 0 : 1;
}
