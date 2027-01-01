// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "GuiTypingWindow.h"
#include "ImGuiHeadless.h"
#include <limits>

inline void typingWindowCases(headless::Context& ui, void (*check)(bool,const char*)) {
    using namespace pom68k;
    using namespace pom68k::gui;
    int count = 0;
    auto test = [&](bool ok, const char* label) {
        char msg[100];
        std::snprintf(msg,sizeof msg,"clipboard %03d: %s",++count,label);
        check(ok,msg);
    };
    GuiTypingState st;
    st.showWindow = true;
    st.type = [](std::string,GuestLayout) {};
    auto draw = [&] {
        ImGui::SetNextWindowPos({12,12});
        ImGui::SetWindowSize(kTypingWindowTitle,{620,620});
        drawTypingWindow(st);
    };
    ui.frame(draw);
    ui.frame(draw);

    // 1–40. Use a short editor to put each possible UTF-8 width at its edge.
    const std::string chars[] = {"z","\xC3\xA9","\xE2\x80\x94","\xF0\x9F\x8C\x8D"};
    std::string input;
    st.hostClipboard = [&] { return input; };
    for (int layout : {0,1}) for (const auto& glyph : chars) for (size_t room = 0; room <= 4; ++room) {
        st.layout = layout;
        st.text.assign(13,0);
        const std::string prefix(12-room,'a');
        input = prefix + glyph;
        const auto expected = glyph.size() <= room ? input : prefix;
        test(ui.click("Paste clipboard",draw) && st.text.data() == expected,
             "paste keeps complete characters");
    }

    // 41–52. A clipboard provider may return different data on its next call.
    struct Clipboard { int reads; const char* value; };
    auto& io = ImGui::GetPlatformIO();
    const auto oldGet = io.Platform_GetClipboardTextFn;
    auto* oldData = io.Platform_ClipboardUserData;
    st.hostClipboard = {};
    st.text.assign(128,0);
    Clipboard provider{};
    io.Platform_ClipboardUserData = &provider;
    io.Platform_GetClipboardTextFn = [](ImGuiContext* ctx) -> const char* {
        auto& p = *static_cast<Clipboard*>(ctx->PlatformIO.Platform_ClipboardUserData);
        return ++p.reads == 1 ? p.value : "changed";
    };
    for (const char* value : {"","a","A B","\t","\n","\r\n","100%","##","\xC3\xA9",
                              "\xE2\x80\x94","\xF0\x9F\x8C\x8D","last\nline"}) {
        provider = {0,value};
        test(ui.click("Paste clipboard",draw) && provider.reads == 1 &&
             std::string(st.text.data()) == value,"one provider read per click");
    }
    io.Platform_GetClipboardTextFn = oldGet;
    io.Platform_ClipboardUserData = oldData;

    // 53–76. Delay completion across two clicks, including wrap to zero.
    using Status = GuestScrapText::Status;
    constexpr unsigned top = std::numeric_limits<unsigned>::max();
    unsigned seq = 0;
    int requests = 0;
    GuestScrapText result;
    auto setup = [&] {
        st = GuiTypingState{};
        st.showWindow = true;
        st.type = [](std::string,GuestLayout) {};
        st.readScrap = [&] { ++requests; };
        st.scrap = [&] { return std::pair{result,seq}; };
        ui.frame(draw);
        ui.frame(draw);
    };
    auto logged = [&] {
        std::string log;
        ui.frame([&] {
            ImGui::LogToBuffer();
            draw();
            log = ImGui::GetCurrentContext()->LogBuffer.c_str();
            ImGui::LogFinish();
        });
        return log;
    };
    for (unsigned start : {0u,1u,top-1,top}) for (auto status : {Status::Ok,Status::NoText,Status::Purged}) {
        seq = start;
        requests = 0;
        result.status = Status::Ok;
        result.utf8 = "previous";
        setup();
        const bool clicked = ui.click("Read guest clipboard",draw);
        ui.click("Read guest clipboard",draw);
        test(clicked && requests == 1 && !ui.find("Copy to host") &&
             logged().find("reading on") != std::string::npos,"one outstanding read");
        ++seq;
        result.status = status;
        result.utf8 = "updated";
        result.reason = status == Status::NoText ? "no TEXT" : "purged";
        const auto log = logged();
        test(status == Status::Ok ? ui.find("Copy to host") && log.find("updated") != std::string::npos
                                 : !ui.find("Copy to host") && log.find(result.reason) != std::string::npos,
             "completion across sequence boundaries");
    }

    // 77–100. The guest preview is bounded. Copy must retain the full result.
    seq = 0;
    result.status = Status::Ok;
    setup();
    std::string copied;
    st.setHostClipboard = [&](std::string s) { copied = std::move(s); };
    for (const std::string glyph : {"x","\xC3\xA9","\xE2\x80\x94"}) for (size_t room = 0; room < 4; ++room) {
        const std::string prefix(4096-room,'p');
        result.utf8 = prefix + glyph + "tail";
        result.macBytes = unsigned(prefix.size()+5);
        const bool clicked = ui.click("Read guest clipboard",draw);
        ++seq;
        const auto log = logged();
        const auto expected = glyph.size() <= room ? result.utf8.substr(0,4096) : prefix;
        // ImGui logs multiline fields inside "{ ... }".
        test(clicked && log.find(expected + " }") != std::string::npos,
             "preview ends on a character boundary");
        copied.clear();
        test(ui.click("Copy to host",draw) && copied == result.utf8,"copy includes preview overflow");
    }
    check(count == 100,"typing window case count");
}
