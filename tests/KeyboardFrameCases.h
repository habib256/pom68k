// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "GuiScreen.h"
#include "ImGuiHeadless.h"
#include <utility>
#include <vector>

inline void keyboardFrameCases(headless::Context& ui, void (*check)(bool,const char*)) {
    using namespace pom68k::gui;
    using Events = std::vector<std::pair<int,bool>>;
    struct Machine {
        struct Cmd { enum Type { Key } type; int code, down; };
        Events keys;
        void push(Cmd cmd) { keys.emplace_back(cmd.code,cmd.down != 0); }
    } machine;
    Events trace;
    int count = 0;
    auto& io = ImGui::GetIO();
    const bool saved = io.ConfigMacOSXBehaviors;
    for (int model : {0,1,2}) for (bool mac : {false,true}) {
        io.ConfigMacOSXBehaviors = mac;
        const bool compact = model == 2;
        AdbKeyboard adb;
        CompactKeyboard classic;
        auto frame = [&](bool editing = false) {
            ui.frame([&] {
                const bool old = io.WantTextInput;
                io.WantTextInput = editing;
                auto tap = [&](uint8_t code,bool down) { trace.emplace_back(code,down); };
                if (compact) classic.frame(machine,tap);
                else if (model) adb.frameLegacy(machine,tap);
                else adb.frame(machine,tap);
                io.WantTextInput = old;
            });
        };
        auto expect = [&](const Events& expected, const char* label) {
            char msg[128];
            std::snprintf(msg,sizeof msg,"keyboard %03d: model %d, mac %d, %s",
                          ++count,model,int(mac),label);
            check(machine.keys == expected && trace == expected,msg);
            machine.keys.clear();
            trace.clear();
        };
        // Eight physical modifiers. A compact has no Control or right Option.
        struct Mapping { ImGuiKey key; int code; };
        const Mapping keys[] = {
            {ImGuiKey_LeftSuper,0x37},{ImGuiKey_RightSuper,0x37},
            {ImGuiKey_LeftCtrl,compact ? -1 : 0x36},{ImGuiKey_RightCtrl,compact ? -1 : 0x7D},
            {ImGuiKey_LeftShift,0x38},{ImGuiKey_RightShift,compact ? 0x38 : 0x7B},
            {ImGuiKey_LeftAlt,0x3A},{ImGuiKey_RightAlt,compact ? -1 : 0x7C}
        };
        for (auto [key,code] : keys) {
            ui.key(key,true); frame(); frame();
            ui.key(key,false); frame();
            expect(code < 0 ? Events{} : Events{{code,true},{code,false}},ImGui::GetKeyName(key));
        }

        // A chord can fit entirely between two host redraws per edge.
        for (auto [key,code] : {keys[0],keys[1],keys[4],keys[6]}) {
            ui.key(key,true); ui.key(ImGuiKey_N,true); frame();
            ui.key(ImGuiKey_N,false); ui.key(key,false); frame();
            expect({{code,true},{0x2D,true},{0x2D,false},{code,false}},"modifier + N");
        }

        // Two physical keys share a single guest transition. A key held
        // through a GUI edit must not release its newly pressed sibling.
        const ImGuiKey left = compact ? ImGuiKey_LeftShift : ImGuiKey_LeftSuper;
        const ImGuiKey right = compact ? ImGuiKey_RightShift : ImGuiKey_RightSuper;
        const int code = compact ? 0x38 : 0x37;
        for (bool reverse : {false,true}) {
            const auto a = reverse ? right : left, b = reverse ? left : right;
            ui.key(a,true); frame();
            ui.key(a,false); ui.key(b,true); frame();
            ui.key(b,false); frame();
            expect({{code,true},{code,false}},"same-frame modifier handoff");

            ui.key(a,true); frame();
            frame(true);
            ui.key(b,true); frame();
            ui.key(a,false); frame();
            ui.key(ImGuiKey_A,true); frame();
            ui.key(ImGuiKey_A,false); frame();
            ui.key(b,false); frame();
            expect({{code,true},{code,false},{code,true},{0,true},{0,false},{code,false}},
                   "modifier release after text focus");
        }
        // Keep the distinct ADB tables: normal has the keypad, legacy Escape.
        if (!mac && !compact) {
            for (auto [key,keyCode] : {Mapping{ImGuiKey_Keypad1,0x53},Mapping{ImGuiKey_Escape,0x35}}) {
                ui.key(key,true); frame();
                ui.key(key,false); frame();
                const bool mapped = model ? key == ImGuiKey_Escape : key == ImGuiKey_Keypad1;
                expect(mapped ? Events{{keyCode,true},{keyCode,false}} : Events{},"ADB key table");
            }
        }
    }
    io.ConfigMacOSXBehaviors = saved;
    check(count == 100,"keyboard frame case count");
}
