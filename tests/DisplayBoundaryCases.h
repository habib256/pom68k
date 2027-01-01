// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "GuiDisplay.h"
#include "GuiSpeedGauge.h"
#include <cmath>
#include <cstdio>
#include <limits>

inline void displayBoundaryCases(void (*check)(bool, const char*)) {
    using namespace pom68k::gui;
    int count = 0;
    auto test = [&](bool ok, const char* group) {
        char label[128];
        std::snprintf(label, sizeof label, "display %03d: %s", ++count, group);
        check(ok, label);
    };

    // 1–20. Select over an existing effect, then disable via the checkbox.
    for (auto [input, expected] : {std::pair{"off","off"}, {"0","off"}, {"","off"},
             {"light","light"}, {"leger","light"}, {"léger","light"},
             {"1","arcade"}, {"arcade","arcade"}, {"phosphore","phosphor"},
             {"phosphor","phosphor"}}) {
        GuiDisplayState d;
        d.selectPreset("arcade");
        test(d.selectPreset(input) && d.crtPreset == expected &&
             d.crtOn == (d.crtPreset != "off"), "menu selection");
        d.crtOn = false;
        test(d.sessionPreset() == "off", "disabled effect stays off on reload");
    }

    // 21–32. A collapsed surface should never advance phosphor history.
    GuiDisplayState d;
    d.selectPreset("light");
    int calls = 0;
    d.pass = [&](unsigned t, int w, int h, int x, int y) {
        ++calls;
        return t == 5 && w == 512 && h == 342 && x == 800 && y == 600 ? 7u : 0u;
    };
    for (int bad : {0, -1}) for (int axis = 0; axis < 4; ++axis) {
        int a[] = {512,342,800,600};
        a[axis] = bad;
        calls = 0;
        test(d.shown(5,a[0],a[1],a[2],a[3]) == 5 && !calls, "empty CRT extent");
    }
    calls = 0;
    test(d.shown(0,512,342,800,600) == 0 && !calls, "missing texture");
    test(d.shown(5,512,342,800,600) == 7 && calls == 1, "CRT arguments");
    test(d.shown(9,512,342,800,600) == 9 && calls == 2, "shader fallback");
    d.crtOn = false;
    test(d.shown(5,512,342,800,600) == 5 && calls == 2, "disabled pass");

    // 33–64. Empty inputs and exact fit on the limiting axis.
    using F = std::numeric_limits<float>;
    for (float v : {0.f,-1.f,F::infinity(),-F::infinity(),F::quiet_NaN()})
        for (int axis = 0; axis < 4; ++axis) {
            float a[] = {800,600,512,342};
            a[axis] = v;
            auto b = letterbox(a[0],a[1],a[2],a[3]);
            test(!b.x && !b.y && !b.w && !b.h, "invalid box");
        }
    for (float edge : {1.f, 217.f, 437.f, 683.f, 1023.f, 1919.f}) {
        auto b = letterbox(edge,4096,640,480);
        test(b.x == 0 && b.w == edge && b.y >= 0 &&
             std::abs(b.h - edge*0.75f) < 0.001f, "width limited");
        b = letterbox(4096,edge,512,342);
        test(b.y == 0 && b.h == edge && b.x >= 0 &&
             std::abs(b.w - edge*512/342) < 0.001f, "height limited");
    }

    // 65–80. Each discontinuity starts a fresh measurement window.
    for (int hz : {1, 1000, 1000000, 25000000}) {
        pom68k::RealtimeGauge g;
        g.observe(0,hz,5);
        auto r = g.observe(hz,hz,6);
        test(r.updated && r.ratio == 1, "steady speed");
        r = g.observe(2*hz,hz,4);
        test(!r.updated && r.ratio == 0, "wall clock rewind");
        // Isolate frequency changes from the preceding rewind.
        g = pom68k::RealtimeGauge{};
        g.observe(2*hz,hz,4);
        r = g.observe(3*hz,2*hz,4.5);
        test(!r.updated && r.ratio == 0, "frequency switch");
        r = g.observe(4*hz,2*hz,5);
        test(r.updated && r.ratio == 1, "new frequency");
    }

    // 81–100. The first down event has no known prior hold time.
    for (int fps : {10,24,30,50,59,60,75,120,144,240}) {
        GuiDisplayState s;
        s.kiosk = true;
        bool early = false;
        const int frames = (7*fps + 9)/10;
        for (int i = 0; i < frames; ++i)
            early |= s.quitChord(true, double(i)/fps);
        test(!early, "no early quit");
        test(s.quitChord(true, double(frames)/fps), "quit after 700 ms");
    }
    check(count == 100, "display case count");
}
