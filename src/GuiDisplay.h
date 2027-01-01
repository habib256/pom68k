// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// GuiDisplay -- how the emulated screen is shown: the docked window of the
// desktop, or the whole monitor in cabinet ("kiosk") mode, with the CRT
// glass pass on either. Ported from NeoST's kiosk mode and CRT look on
// 2026-09-16 (docs/KIOSK.md there); what POM68K keeps of it:
//
//   • --kiosk / POM68K_KIOSK=1, or Ctrl+Alt+F at any time: exclusive full screen on
//     the primary monitor, no menu bar, no window, the mouse captured and
//     the cursor hidden. Ctrl+Alt+F again, Alt+F4 or Ctrl+Shift+Q (held ~0.7 s)
//     leave. The switch is a GLFW monitor change between two frames; the
//     machine runs on, the docked layout is kept alive for the return.
//   • --crt=<preset> / POM68K_CRT, or the Display menu: the CrtEffectStack
//     pass — presets light / arcade / phosphor, every slider live in
//     « CRT settings ». Opt-in; when the shader cannot compile the raw
//     screen is shown and the menu says so.
//
// The kiosk flag is process-wide on purpose: the windows a runner draws
// (Disques) ask it before drawing, the shell skips its bar and every
// secondary window, and the smoke scenario keeps the window hidden — a
// hidden window is never sent to a monitor.

#pragma once

#include "CrtParams.h"

#include <atomic>
#include <cmath>
#include <functional>
#include <string>

namespace pom68k::gui {

// True while the cabinet mode is on. Read by every window that must not
// draw over the full-screen machine.
inline std::atomic<bool>& kioskFlag() {
    static std::atomic<bool> on{false};
    return on;
}
inline bool kioskActive() { return kioskFlag().load(std::memory_order_relaxed); }

struct GuiDisplayState {
    bool kiosk = false;              // requested state (Ctrl+Alt+F, menu, startup)
    bool kioskApplied = false;       // the window is on its monitor
    bool mouseCaptured = false;      // host cursor is held by the Mac screen
    int windowedX = 100, windowedY = 100, windowedW = 1280, windowedH = 800;
    double quitStart = -1;

    bool quitChord(bool down, double now) {
        if (!kiosk || !down) {
            quitStart = -1;
            return false;
        }
        if (quitStart < 0 || now < quitStart) quitStart = now;
        return now >= quitStart + 0.7;
    }

    std::string sessionPreset() const {
        if (!crtOn) return "off";
        return crtPreset == "custom" ? std::string() : crtPreset;
    }

    bool crtOn = false;
    std::string crtPreset = "off";   // last preset applied, "custom" after a slider
    CrtParams crt{};
    // The CRT pass, bound by GuiHostServices in the GL build over its
    // CrtEffectStack: (tex, srcW, srcH, dstW, dstH) → the texture to draw,
    // 0 when the pass is unavailable. Unbound in the headless gates, where
    // the raw texture is shown. `passError` says why a bound pass could
    // not start (empty: fine, or not tried yet) — the menu prints it.
    std::function<unsigned int(unsigned int, int, int, int, int)> pass;
    std::function<std::string()> passError;
    bool showCrtWindow = false;

    // The texture to draw for a srcW × srcH frame shown at dstW × dstH: the
    // CRT pass's output, or the raw texture when the pass is off or failed.
    unsigned int shown(unsigned int tex, int srcW, int srcH, int dstW, int dstH) {
        if (!crtOn || tex == 0 || !pass ||
            srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return tex;
        const unsigned int out = pass(tex, srcW, srcH, dstW, dstH);
        return out ? out : tex;
    }

    bool selectPreset(const std::string& name) {
        if (!applyCrtPreset(name, crt, crtOn)) return false;
        crtPreset = canonicalCrtPreset(name);
        return true;
    }
};

// Where a srcW × srcH screen lands inside an availW × availH surface, the
// pixel ratio kept and the image centred: the letterbox the kiosk and the
// docked window both use. Pure, gated by gui_windows_test.
struct Letterbox {
    float x = 0, y = 0, w = 0, h = 0;
};
inline Letterbox letterbox(float availW, float availH, float srcW, float srcH) {
    Letterbox b;
    if (availW <= 0 || availH <= 0 || srcW <= 0 || srcH <= 0) return b;
    if (!std::isfinite(availW) || !std::isfinite(availH) ||
        !std::isfinite(srcW) || !std::isfinite(srcH)) return b;
    // Keep the limiting edge exact, even for fractional scale factors.
    if (double(availW) * srcH <= double(availH) * srcW) {
        b.w = availW;
        b.h = float(double(availW) * srcH / srcW);
    } else {
        b.h = availH;
        b.w = float(double(availH) * srcW / srcH);
    }
    b.x = (availW - b.w) * 0.5f;
    b.y = (availH - b.h) * 0.5f;
    return b;
}

// GuiDisplayWindow.cpp: once per frame, before anything is drawn — the
// Ctrl+Alt+F toggle and the quit chords. Returns true when a quit chord
// fired; the monitor switch itself is GuiShell.cpp's (it needs the window).
bool kioskChords(GuiDisplayState& d);
// The « Display » menu (inside an open menu bar) and the settings window.
void drawDisplayMenu(GuiDisplayState& d);
void drawCrtWindow(GuiDisplayState& d);

} // namespace pom68k::gui
