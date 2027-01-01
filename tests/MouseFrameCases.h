// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "GuiScreen.h"
#include "ImGuiHeadless.h"
#include <cmath>

template<class HostState, class Host>
void mouseFrameCases(headless::Context& ui, void (*check)(bool,const char*)) {
    using namespace pom68k::gui;
    int count = 0;
    auto test = [&](bool ok,const char* label) {
        char msg[100];
        std::snprintf(msg,sizeof msg,"mouse %03d: %s",++count,label);
        check(ok,msg);
    };
    GuiDisplayState display;
    ScreenInput input;
    HostState host;
    int buttons = 0, dx = 0, dy = 0;
    float zoom = 1;
    auto draw = [&] {
        ImGui::SetNextWindowPos({80,60});
        ImGui::SetNextWindowSize({320,240});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
        ImGui::Begin("Mouse fixture",nullptr,ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking);
        input.frame(display,Host{&host},0,{640/zoom,480/zoom},
                    [&](int x,int y) { dx += x; dy += y; },
                    [&](int b,bool down) {
                        if (down) buttons |= 1<<b;
                        else buttons &= ~(1<<b);
                    });
        ImGui::End();
        ImGui::PopStyleVar();
    };
    auto move = [&](int x,int y) { ui.mouseTo(float(x),float(y)); ui.frame(draw); };
    auto press = [&](int b) { ui.mouseDown(b); ui.frame(draw); };
    auto release = [&](int b) { ui.mouseUp(b); ui.frame(draw); };
    auto reset = [&] {
        host = HostState{};
        input = ScreenInput{};
        display = GuiDisplayState{};
        move(240,180);
        ui.frame(draw);
        dx = dy = buttons = 0;
    };
    struct Edge { int x,y; };
    const Edge edges[] = {{-192,0},{192,0},{0,-144},{0,144}};
    // 1–32. Both motion and release belong to the originating screen.
    for (int scale : {1,2}) for (int b : {0,1}) for (auto [x,y] : edges) {
        zoom = float(scale);
        reset();
        press(b);
        move(240+x,180+y);
        test(buttons == (1<<b) && dx == x/scale && dy == y/scale,"drag beyond edge");
        release(b);
        test(!buttons,"release beyond edge");
    }
    // 33–48. Releasing either button must leave the other drag alive.
    zoom = 1;
    for (int first : {0,1}) for (int up : {0,1}) for (auto [x,y] : edges) {
        reset();
        press(first);
        press(1-first);
        move(240+x,180+y);
        release(up);
        move(240+x+4,180+y+6);
        const bool held = buttons == (1<<(1-up)) && dx == x+4 && dy == y+6;
        release(1-up);
        test(held && !buttons,"two-button drag, independent releases");
    }
    // 49–64. The host can still be holding a button when capture ends.
    for (int exit = 0; exit < 4; ++exit) for (int mask = 0; mask < 4; ++mask) {
        reset();
        if (exit == 3) display.kiosk = true;
        else input.setCaptured(Host{&host},true);
        host.left = (mask & 1) != 0;
        host.right = (mask & 2) != 0;
        ui.frame(draw);
        const bool active = buttons == mask && display.mouseCaptured;
        if (exit == 0) host.middle = true;
        if (exit == 1) host.grab = true;
        if (exit == 2) ui.key(ImGuiKey_Delete,true);
        if (exit == 3) display.kiosk = false;
        ui.frame(draw);
        test(active && !buttons && !input.captured && !host.captured &&
             !display.mouseCaptured,"release guest buttons on uncapture");
        if (exit == 2) ui.key(ImGuiKey_Delete,false);
        host.middle = host.grab = host.left = host.right = false;
        ui.frame(draw);
    }
    // 65–80. Time spent over the host desktop contributes no Mac motion.
    for (int scale : {1,2}) for (auto [x,y] : edges) {
        zoom = float(scale);
        reset();
        move(240+x,180+y);
        move(240,180);
        test(!dx && !dy,"no pointer jump on re-entry");
        dx = dy = 0;
        move(248,176);
        test(dx == 8/scale && dy == -4/scale,"next in-screen delta is preserved");
    }
    // 81–100. Subpixel movement accumulates across captured frames.
    for (float scale : {0.5f,1.f,1.25f,2.f,4.f})
        for (int sx : {-1,1}) for (int sy : {-1,1}) {
            zoom = scale;
            reset();
            input.setCaptured(Host{&host},true);
            for (int i = 0; i < 8; ++i) {
                host.cx += sx * scale * 0.375;
                host.cy += sy * scale * 0.625;
                ui.frame(draw);
            }
            test(dx == 3*sx && dy == 5*sy,"fractional captured movement");
            input.setCaptured(Host{&host},false);
            ui.frame(draw);
        }
    check(count == 100,"mouse frame case count");
}
