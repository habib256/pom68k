// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// ── The shared beyond-boot engine ──
//
// One implementation of the two scenarios every machine owes past its boot
// etalon (`TODO.md` § 2, the depth axis):
//
//   soak    — idle ~3 emulated minutes after the Finder: the Time global
//             must advance in step (the gate that catches the MCU-overclock
//             class), the CPU must not halt, and the Finder must still be
//             up at the end.
//   persist — Cmd-N creates a folder: the disk image bytes change, the
//             catalog name appears (FolderProbe: the signal is the count
//             that CHANGES, not the biggest count), and after a hard reset
//             the machine boots back off the modified — deliberately
//             dirty — volume with the folder still there. Cmd-N is the
//             FINDER's, so the leg first makes sure the Finder is the
//             application receiving it (`focusFinder`/`frontApp`) — a
//             volume whose Startup Items launch an application leaves that
//             one in front, and it answers Cmd-N with something else.
//
// The first four machines (LC II, Q605, IIvx, IIsi) started with private
// copies of these flows; IIvx and IIsi now route their persist legs here,
// and extending to the whole roster made an engine worth having. What stays
// PER MACHINE is exactly what really differs: the rig
// and its assets, the boot loop, the Finder signature (each boot etalon's
// own thresholds), the Time read (physical peek where low memory is
// physical, the PMMU translation `debugTranslate` on RAM-based-video machines), and the
// reboot procedure. Ordinary keys use the 150-frame hold everywhere — it
// outlasts a Slow Keys acceptance delay and a normal keyboard accepts it
// just the same (the ten-month-red-gate lesson, `pom68k-81-image-slow-keys`).
// A machine may separately lengthen the pause that establishes Command
// before N when its ADB poll can otherwise return both in one packet.
//
// The hooks are std::function on purpose: eight thin gates bind lambdas
// over their rig, and a test pays nothing for the indirection.

#pragma once
#include "FolderProbe.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace beyondboot {

struct Hooks {
    const char* name;                          // "Macintosh LC III"
    std::function<void(long)> frames;          // run n 60 Hz frames
    std::function<bool()> halted;
    std::function<bool()> finderUp;            // the boot etalon's signature
    std::function<bool(uint32_t*)> time;       // Mac clock (seconds); false = unreadable
    std::function<void(uint8_t, bool)> key;    // ADB/M0110 code, down/up
    int commandSettleFrames = 6;               // establish Cmd before queueing N
    std::function<std::vector<uint8_t>&()> disk;
    std::function<bool()> reboot;              // hard reset → Finder again
    std::function<void(const char*)> dump;     // POM68K_DUMP screenshot, or {}
    // Optional: called at the persist gesture's peak — Cmd held, 'n' down
    // for ~75 frames — so a gate can print the guest's own KeyMap and turn
    // "no folder appeared" into a verdict: keys-never-arrived vs
    // Finder-ignored-them. The adb_key_probe lesson: never diagnose an
    // input path without sampling KeyMap DURING the gesture.
    std::function<void()> probe;
    // Optional: rouse the machine after the idle soak, the way a user would
    // (a mouse wiggle), BEFORE the final Finder check. Machines whose System
    // blanks the display after a few idle minutes (7.5.x screen dimming on
    // Sonora — hardware video blank, all-black frame) need it; a machine
    // that never blanks passes with or without. The wake is part of what the
    // soak proves on such a machine: idle survival AND waking from it.
    std::function<void()> wake;
    // Optional: blocks the guest has WRITTEN to its boot volume so far
    // (ScsiDisk::writeBlocks). The persist flow polls it instead of
    // budgeting a fixed number of frames for the flush — see persist().
    std::function<long()> writes;
    // Optional: a user gesture that makes the guest TOUCH the medium, run
    // once, ten seconds into the flush poll, and only while nothing has
    // landed. A Mac does not flush a volume on a timer — it flushes it
    // when something needs the disk — and eleven of the twelve machines
    // here have something that does within seconds of the gesture. The
    // twelfth is the PowerBook Duo: its System 7.5.x is PowerBook system
    // software, whose whole purpose is to keep the drive still, so the
    // catalog sits in the File Manager's cache and an idle desktop never
    // disturbs it. Giving the gate a way to be that "something" is not a
    // workaround for a defect — it is the difference between "the machine
    // cannot write" and "nobody asked it to".
    std::function<void()> stir;
    // Optional pair, and they belong together: WHO receives the gesture.
    // `frontApp` is the guest's own answer ($910 CurApName under
    // MultiFinder is the frontmost application — `FinderSignature.h`), and
    // `focusFinder` brings the Finder to the front the way a user would,
    // with a click on the desktop. A gate that binds neither keeps the old
    // behaviour exactly, which is what the eleven green legs want; a gate
    // that binds them turns "the gesture went somewhere else" from a silent
    // wrong answer into a named one. See persist().
    std::function<std::string()> frontApp;
    std::function<void()> focusFinder;
    // Optional: the guest's own word that Cmd-N would create a folder NOW
    // — on the IIfx, the File menu's New Folder item is enabled. A Finder
    // that has only just drawn its desktop enables its menus in two passes
    // a few ticks apart, and a Cmd-N whose key-down arrives between them
    // reaches MenuKey with the item disabled: MenuKey returns 0 and nothing
    // is created — on the core before the 990e3d5 rebase as on the core
    // after it, at a phase five frames apart (`CHANGELOG.md` 2026-12-15,
    // `iifx_persist_etalon`). persist() polls this before the gesture; a
    // gate that binds nothing gestures at once, as before.
    std::function<bool()> ready;
};

inline int soak(const Hooks& h) {
    uint32_t t0 = 0;
    if (!h.time(&t0)) {
        std::fprintf(stderr, "FAIL: Time global unreadable before the soak\n");
        return 1;
    }
    const long kSoak = 10800;                  // 180 s of 60 Hz frames
    h.frames(kSoak);
    uint32_t t1 = 0;
    const bool readable = h.time(&t1);
    const long dt = readable ? long(t1 - t0) : -1;
    if (h.wake) h.wake();                      // un-blank before judging
    if (h.dump) h.dump("soak");
    const bool alive = h.finderUp();
    std::printf("soak: %ld s elapsed on the Mac clock (want 135-225), "
                "halted=%d, Finder %s\n",
                dt, h.halted() ? 1 : 0, alive ? "still up" : "GONE");
    const bool ok = readable && !h.halted() && dt >= 135 && dt <= 225 && alive;
    std::printf("%s — %s soak\n", ok ? "PASSED" : "FAILED", h.name);
    return ok ? 0 : 1;
}

// Stage markers, interleaved with POM68K_SCSI_TRACE's CDB stream so "the
// guest read the catalog and refused to write it" can be told apart from
// "the guest never touched the disk again". Tied to the same knob: the
// markers are only meaningful next to the commands they bracket.
inline void mark(const char* what) {
    static const bool on = getenv("POM68K_SCSI_TRACE") != nullptr;
    if (on) std::fprintf(stderr, "[beyond] %s\n", what);
}

inline int persist(const Hooks& h) {
    // ── Whose gesture is it? ────────────────────────────────────────────
    // Cmd-N is the FINDER's New Folder, and everything below assumed the
    // Finder was the application receiving it because on eleven volumes it
    // is. On the Duo's 7.5.5 volume it is not: System 7.5 puts **Stickies**
    // in Startup Items, it comes up frontmost over a perfectly good Finder
    // desktop, and its own File menu has a New Note on Cmd-N. So the
    // gesture opened a sticky note, the `stir` click landed on the empty
    // menu bar to the right of Stickies' four menus (232 px is where the
    // FINDER's "Special" title is), nothing was ever asked to flush, and
    // the gate printed a true sentence about the wrong machine state:
    // "NO candidate folder name appeared, image UNCHANGED".
    //
    // The screen said so all along — the dumps carry Stickies' menu bar —
    // and no assertion looked. So: bring the Finder to the front, then ask
    // the GUEST who is in front, and stop here if it is not the Finder.
    // `CHANGELOG.md` 2026-08-15.
    if (h.focusFinder) h.focusFinder();
    if (h.frontApp) {
        const std::string app = h.frontApp();
        std::printf("persist: frontmost application \"%s\"\n", app.c_str());
        if (app != "Finder") {
            std::printf("FAILED — %s persist: Cmd-N would go to \"%s\", "
                        "not the Finder\n", h.name, app.c_str());
            return 1;
        }
    }
    // Wait for the gesture to mean something to the guest: a few
    // consecutive ready frames (the menu list is rebuilt in place while the
    // Finder adjusts it), capped so a volume whose menus this hook cannot
    // read still gets its gesture.
    if (h.ready) {
        const long kReadyCap = 600, kReadyRun = 3;
        long waited = 0, run = 0;
        while (waited < kReadyCap && run < kReadyRun) {
            h.frames(1);
            waited++;
            run = h.ready() ? run + 1 : 0;
        }
        std::printf("persist: %s after %ld frames\n",
                    run >= kReadyRun ? "guest ready" : "guest NOT ready, gesturing anyway",
                    waited);
    }
    std::vector<uint8_t>& disk = h.disk();
    long before[folderprobe::kCount];
    folderprobe::sample(disk, before, "before");
    const std::vector<uint8_t> snap = disk;
    // Captured HERE, not after the gesture: the flush can land while the
    // keys are still being held, and a counter sampled afterwards would
    // wait for a second write that never comes.
    const long w0 = h.writes ? h.writes() : 0;

    auto hold = [&](uint8_t code, int frames) {
        h.key(code, true);
        h.frames(frames);
        h.key(code, false);
        h.frames(6);
    };
    auto gesture = [&]() {
        mark("gesture: Cmd-N down");
        h.key(0x37, true);                         // Cmd down
        // On the IIvx, six frames let both transitions land in one two-byte
        // Talk R0 response; the physical keyboard/MAME byte order can then
        // present the newer 'n' first. KeyMap ends up with both bits live, but
        // the Event Manager has already posted an unmodified N. Other buses —
        // notably IIfx — require the historical short modifier interval, so the
        // rig chooses this pause instead of imposing one timing on every ADB.
        h.frames(h.commandSettleFrames);
        h.key(0x2D, true);                         // 'n' down, held past Slow Keys
        h.frames(75);
        if (h.probe) h.probe();                    // both keys should be live NOW
        if (h.dump) h.dump("gesture");             // the screen AT the peak
        h.frames(75);
        h.key(0x2D, false);
        h.frames(6);
        h.key(0x37, false);
        h.frames(120);                             // rename field appears
        mark("commit: Return");
        hold(0x24, 150);                           // Return — commit the name
    };
    gesture();
    mark("flush poll starts");

    // ── Wait for the FLUSH, do not budget for it ────────────────────────
    // Creating the folder and landing it on the medium are two different
    // events. The Finder's half is fast — a screen dump at the gesture's
    // peak shows the icon already on the desktop — but the catalog, the
    // volume bitmap and the MDB live in the File Manager's cache until
    // something flushes the volume, and how long THAT takes is a property
    // of the machine and its System, not a constant. The original fixed
    // 900 frames (~15 s) was tuned on the Egret/Cuda 7.5/8.1 volumes and
    // silently mis-judged the slower ones: the Plus and the Mac II created
    // the folder every run and were failed for it, because the gate
    // sampled the image before the write existed.
    //
    // So poll the write counter and stop at the first byte that lands.
    // Faster than the old budget where the guest is quick, correct where
    // it is not; a gate that cannot see the counter keeps the old budget.
    const long kFlushCap = 7200;               // 2 emulated minutes
    long waited = 0;
    if (h.writes) {
        // Ten seconds of "did it write on its own?" before the stir hook
        // gets its turn — long enough that a machine which flushes never
        // reaches it (they all land inside a second), short enough not to
        // spend a minute of wall clock on one that never will.
        const long kStirAt = 600;
        while (waited < kFlushCap && h.writes() == w0) {
            h.frames(60);
            waited += 60;
            if (h.stir && waited == kStirAt) { mark("stir"); h.stir(); }
        }
        const bool landed = h.writes() != w0;
        // The old fixed budget, kept AFTER the first write rather than
        // instead of it: a gate that was green on 900 frames still gets
        // its 900 to finish the catalog + bitmap + MDB burst.
        // 0 = the flush landed during the gesture itself, before this poll.
        std::printf("persist: first write %ld frames after the commit%s\n",
                    waited, landed ? "" : " — NONE within the cap");
        h.frames(900);
    } else {
        h.frames(900);
    }

    long after[folderprobe::kCount];
    folderprobe::sample(disk, after, "after");
    const bool wrote = disk != snap;
    const size_t grew = folderprobe::grew(before, after);
    std::printf("persist: %s, image %s\n",
                grew < folderprobe::kCount
                    ? (std::string("'") + folderprobe::kNames[grew] + "' " +
                       std::to_string(before[grew]) + " -> " +
                       std::to_string(after[grew])).c_str()
                    : "NO candidate folder name appeared",
                wrote ? "modified" : "UNCHANGED");
    if (h.dump) h.dump("persist");

    // Reboot on the modified volume — deliberately dirty (no clean unmount
    // before the reset); surviving THAT is part of what "persist" claims.
    // A machine whose `stir` ended the session through the System (the Duo
    // shuts down from the Finder's Special menu) reboots off a CLEANLY
    // unmounted volume instead, and proves the weaker half here and the
    // System's own unmount path in exchange.
    mark("reboot");
    const bool rebooted = h.reboot();
    if (h.dump) h.dump("reboot");              // the screen it came back to
    long survived[folderprobe::kCount];
    folderprobe::sample(disk, survived, "reboot");
    const bool kept = grew < folderprobe::kCount && survived[grew] > before[grew];
    std::printf("persist: reboot %s, folder %s\n",
                rebooted ? "reached the Finder" : "FAILED",
                kept ? "survived" : "did NOT survive");
    const bool ok = wrote && grew < folderprobe::kCount && rebooted && kept;
    std::printf("%s — %s persist\n", ok ? "PASSED" : "FAILED", h.name);
    return ok ? 0 : 1;
}

// Entry point: dispatch on POM68K_BEYOND (default "soak").
inline int run(const Hooks& h) {
    const char* m = getenv("POM68K_BEYOND");
    const std::string mode = m ? m : "soak";
    if (mode == "soak") return soak(h);
    if (mode == "persist") return persist(h);
    std::fprintf(stderr, "FAIL: unknown POM68K_BEYOND=%s\n", mode.c_str());
    return 1;
}

// ── Shared screen helpers (every gate draws the same statistics) ────────

inline double darkRatio(const std::vector<uint32_t>& fb, int W,
                        int x0, int x1, int y0, int y1) {
    if (fb.size() < size_t(W) * y1) return -1.0;
    long dark = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            uint32_t p = fb[size_t(y) * W + x];
            int luma = (2 * int((p >> 16) & 0xFF) + 5 * int((p >> 8) & 0xFF)
                      + int(p & 0xFF)) / 8;
            if (luma < 0x80) dark++;
        }
    return double(dark) / (double(x1 - x0) * (y1 - y0));
}

// Fraction of pixels whose luminance is at or above `floor` (near-white
// when floor is 0xE0): the menu bar's white, an alert's body.
inline double lightRatio(const std::vector<uint32_t>& fb, int W,
                         int x0, int x1, int y0, int y1, int floor = 0xE0) {
    if (fb.size() < size_t(W) * y1) return -1.0;
    long light = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            uint32_t p = fb[size_t(y) * W + x];
            int luma = (2 * int((p >> 16) & 0xFF) + 5 * int((p >> 8) & 0xFF)
                      + int(p & 0xFF)) / 8;
            if (luma >= floor) light++;
        }
    return double(light) / (double(x1 - x0) * (y1 - y0));
}

// ── The Finder signature, colour desktops included ──────────────────────
// The historical pair — menu bar dark ratio < 0.30, desktop dark ratio in
// a band — reads a 1-bit dither (0.50) and the GIST PERSO orange/green
// weave (mid luminance) but not a desktop that is LIGHT and uniform: stock
// System 7.5.3 on an 8-bpp all-in-one draws a checkerboard of (192,192,192)
// and (135,135,135), luma 0x87-0xC0, dark 0.02 — and read as "no Finder" on
// a finished desktop (2026-09-16, aio_boot_fail.ppm). Two facts separate a
// desktop from a white screen or a hung "Welcome to Macintosh":
//   • the MENU BAR is mostly near-white AND carries dark glyphs;
//   • the DESKTOP strip is mostly INK — anything below near-white: a
//     dither's black half (0.50), a weave (1.0), a grey checkerboard (1.0),
//     where a white window body or an alert is 0.
// The dialog rule keeps its run length, on NEAR-WHITE (blue >= 0xE0) so a
// light grey desktop cannot fake an alert's body.
struct DesktopSignature {
    double menuDark = 0, menuWhite = 0, deskDark = 0, deskInk = 0;
    int lightRun = 0;
    bool finder = false;
};
inline int lightRun(const std::vector<uint32_t>& fb, int W, int H);
inline constexpr int kDialogRun = 200;
inline DesktopSignature desktopSignature(const std::vector<uint32_t>& fb,
                                         int W, int H,
                                         int deskX0, int deskX1,
                                         int deskY0, int deskY1) {
    DesktopSignature s;
    s.menuDark = darkRatio(fb, W, 0, W, 2, 16);
    s.menuWhite = lightRatio(fb, W, 0, W, 2, 16);
    s.deskDark = darkRatio(fb, W, deskX0, deskX1, deskY0, deskY1);
    s.deskInk = 1.0 - lightRatio(fb, W, deskX0, deskX1, deskY0, deskY1);
    s.lightRun = lightRun(fb, W, H);
    s.finder = s.menuDark > 0.01 && s.menuDark < 0.30 && s.menuWhite > 0.60 &&
               s.deskInk > 0.35 && s.lightRun < kDialogRun;
    return s;
}

// ── "Is a modal dialog up?" ─────────────────────────────────────────────
// The longest horizontal run of LIGHT pixels below the menu bar. Every
// boot signature here is a pair of dark ratios, and every one of them is
// satisfied WITH an alert on screen — which is how three gates came to
// send a whole persist gesture into a modal dialog that swallows keys, and
// be read as broken input paths for it. A ratio cannot fix that: it has to
// guess where the box is, and the first attempt sampled a band the alert
// only half covered and passed anyway. A run length does not care where
// the box is. Measured on the gates' own dumps: clean desktops 47 (Plus),
// 65, 70 (Mac II) — a dither cannot hold a light run — against 381 for the
// alert both the 7.5.5 and the 7.1 volumes open at boot. Judge at 120.
inline int lightRun(const std::vector<uint32_t>& fb, int W, int H) {
    int best = 0;
    for (int y = 30; y < H - 30; y += 2) {
        if (fb.size() < size_t(y) * size_t(W) + size_t(W)) break;
        int run = 0;
        for (int x = 0; x < W; x++) {
            // Near-white, not merely light: stock 7.5.3's grey desktop
            // (blue 0x87/0xC0) held a 640-wide "run" at 0x80 (2026-09-16).
            if ((fb[size_t(y) * W + x] & 0xFF) >= 0xE0) {
                if (++run > best) best = run;
            } else {
                run = 0;
            }
        }
    }
    return best;
}
// 200, not 120: a desktop can put two icon LABELS side by side (measured
// 129 on a Mac II desktop carrying two volume icons in adjacent columns),
// and that must not read as a dialog. The alert measures 381, so the gap
// is wide either way. (kDialogRun is declared with desktopSignature above.)

inline void dumpPpm(const char* name, const std::vector<uint32_t>& fb,
                    int W, int H) {
    if (!getenv("POM68K_DUMP")) return;
    FILE* fp = fopen(name, "wb");
    if (!fp) return;
    std::fprintf(fp, "P6\n%d %d\n255\n", W, H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint32_t p = fb[size_t(y) * W + x];
            uint8_t rgb[3] = { uint8_t(p >> 16), uint8_t(p >> 8), uint8_t(p) };
            fwrite(rgb, 1, 3, fp);
        }
    fclose(fp);
}

// The boot etalons' shared image fixup: some images carry no $6A driver
// descriptor, which the ROM's boot scan requires.
inline void ensureBootDriverType(std::vector<uint8_t>& img) {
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

} // namespace beyondboot
