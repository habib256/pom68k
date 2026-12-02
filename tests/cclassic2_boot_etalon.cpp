// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// Phase C gate: the Macintosh Color Classic II / Performa 275 boots
// System 7.5 to the Finder — the LC 550 board (Sonora AIO, 68030 @
// 33.33 MHz, Cuda 341S0060 firmware LLE, EDE66CBD universal ROM, model
// longword $A55A0101) in the Color Classic case with the built-in
// 512×384 Trinitron: monitor sense 2 selects the ROM machine-table entry
// with video type $4D (sense 6 would pick the LC 550's $4A — see
// docs/LC520_BRINGUP.md). Comes up 8-bpp color like the LC 520/550.
// Soft-skips without the ROM or a bootable hdv/ image.

#include "AgentBootProbe.h"
#include "CacheInhibitProbe.h"
#include "AssetFingerprint.h"
#include "FinderSignature.h"
#include "SonoraMemory.h"
#include "SonoraVideo.h"
#include "SonoraCpu.h"
#include "PixelPin.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

static std::string find(const char* rel) {
    return testasset::find(rel);
}

// Same DDM ddType $6A fixup as lc3_boot_etalon.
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
    std::string rom = find("roms/maclc520.rom");
    if (rom.empty())
        rom = find("roms/1MB ROMs/1993-10 - EDE66CBD - Color Classic II & LC 550 & Performa 275,550,560 & Macintosh TV.ROM");
    std::string img = find("hdv/GISTPERSO-boot.vhd");
    if (img.empty()) img = find("hdv/boot.vhd");
    if (img.empty()) img = find("hdv/System 7.5 HD.dsk");
    if (rom.empty() || img.empty()) {
        std::printf("SKIP: needs the 1 MB EDE66CBD ROM + a bootable hdv/ image\n");
        return 0;
    }
    testasset::report({ rom, img });

    std::ifstream in(rom, std::ios::binary);
    std::vector<uint8_t> romData((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
    if (romData.size() != SonoraMemory::kRomSize) {
        std::fprintf(stderr, "FAIL: ROM is %zu bytes, want 1 MB\n", romData.size());
        return 1;
    }

    SonoraMemory mem(pom68k::defaultCoreConfig(), 0x800000,
                     SonoraMemory::kCpuHzPlus,
                     SonoraMemory::kIdLc550, /*cudaAdb=*/true);
    if (!mem.loadRom(romData)) { std::fprintf(stderr, "FAIL: bad ROM\n"); return 1; }
    mem.setMonitorSense(2);                  // built-in 512×384 Trinitron
    std::printf("ADB: %s\n", mem.egretLleActive() ? "Cuda firmware LLE" : "HLE");
    SonoraCpu cpu(mem, jit::defaultResolvedConfig(),
                  pom68k::defaultCoreConfig().cpu, /*withFpu=*/true);
    mem.setCpu(&cpu);
    cpu.hardReset();
    if (!mem.attachScsi(img)) { std::fprintf(stderr, "FAIL: bad disk image\n"); return 1; }
    if (!agentboot::install(mem)) return 1;
    if (!cimap::prepare(mem)) return 1;
    ensureBootDriverType(mem.scsiDisk().image());

    while (mem.cpuHeld()) mem.tick(1000);
    const int64_t kFrame = SonoraMemory::kCpuHzPlus / 60;
    long limit = 16000;
    if (const char* n = getenv("POM68K_FRAMES")) limit = atol(n);
    for (long f = 0; f < limit && !cpu.isHalted(); f++)
        cpu.runCycles(kFrame);
    if (cpu.isHalted()) { std::fprintf(stderr, "FAIL: CPU halted (double fault)\n"); return 1; }

    SonoraVideo video(mem);
    std::vector<uint32_t> fb;
    video.decode(fb);
    int W = 0, H = 0;
    video.size(W, H);
    // Luminance-weighted signature — 8-bpp color desktop weave rationale in
    // lc520_boot_etalon.cpp.
    auto darkRatio = [&](int x0, int x1, int y0, int y1) {
        long dark = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                uint32_t p = fb[size_t(y) * W + x];
                int luma = (2 * int((p >> 16) & 0xFF) + 5 * int((p >> 8) & 0xFF)
                          + int(p & 0xFF)) / 8;
                if (luma < 0x80) dark++;
            }
        return double(dark) / (double(x1 - x0) * (y1 - y0));
    };
    double menuBar = darkRatio(0, W, 2, 16);
    // ── The desktop weave is NOT a boot criterion here, and cannot be ────
    // It was: a dark ratio over the bottom strip, "unambiguously desktop
    // (0.79)" — chosen after the right-hand column had already been found
    // measuring an open window's interior. Both readings measure the
    // reference volume's SAVED FINDER LAYOUT, which is a mutable file: the
    // strip read 0.27 on 2026-08-16 because `GISTPERSO-boot.vhd` now opens
    // a second window ("JEUX") across the bottom, over a Finder that is
    // perfectly up — menu bar, icons, two windows, desktop pattern. There
    // is no strip of a 512×384 screen a user cannot cover.
    // So the criteria are the two `FinderSignature.h` terms no volume
    // layout can move: the guest's own answer to who is running, and the
    // menu bar's light run. The weave stays PRINTED — it is a good first
    // thing to read when this gate goes red, just not a boot criterion.
    double desktop = darkRatio(0, W, H - 110, H - 10);
    const std::string app = findersig::curApName(mem);
    const int menuRun = findersig::menuBarRun(fb, W, H);
    if (getenv("POM68K_DUMP")) {
        FILE* fp = fopen("cclassic2_screen.ppm", "wb");
        std::fprintf(fp, "P6\n%d %d\n255\n", W, H);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint32_t p = fb[size_t(y) * W + x];
                uint8_t rgb[3] = { uint8_t(p >> 16), uint8_t(p >> 8), uint8_t(p) };
                fwrite(rgb, 1, 3, fp);
            }
        fclose(fp);
    }

    std::printf("mode %dx%d depth %d; menu bar dark %.2f (want <0.30), "
                "menu run %d (want >=%d), CurApName \"%s\", desktop weave "
                "%.2f (printed, not asserted), SCSI commands %ld\n",
                W, H, mem.videoDepth(), menuBar, menuRun,
                findersig::menuBarRunFloor(W), app.c_str(), desktop,
                mem.scsi().commands);

    bool ok = W == 512 && H == 384 && mem.videoDepth() == 3
           && menuBar < 0.30 && menuRun >= findersig::menuBarRunFloor(W)
           && agentboot::finderOrAgent(app) && mem.scsi().commands > 50;
    // …and the same screen pinned by its PIXELS (tests/PixelPin.h).
    const pixelpin::Result pin = pixelpin::settleAndHash(
        [&](std::vector<uint32_t>& out) { video.decode(out); },
        [&](long frames) {
            for (long f = 0; f < frames && !cpu.isHalted(); f++)
                cpu.runCycles(kFrame);
        },
        [&] { return mem.scsi().commands; },
        W, H, /*menuRows=*/20);
    ok = pixelpin::check("cclassic2_boot_etalon", pin) && ok;
    std::printf("%s\n", ok ? "PASSED — Macintosh Color Classic II booted to the Finder"
                           : "FAILED");
    ok = agentboot::check(mem, cpu, kFrame, ok);
    ok = cimap::check(mem, cpu, kFrame, ok);
    return ok ? 0 : 1;
}
