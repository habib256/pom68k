// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "GuiSerialWindow.h"
#include "ImGuiHeadless.h"
#include "SerialTerminal.h"
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

inline void serialTerminalCases(headless::Context& ui, void (*check)(bool, const char*)) {
    using namespace pom68k::gui;
    using Dir = SerialTerminal::Direction;
    constexpr Dir guest = Dir::FromGuest, host = Dir::ToGuest;
    int count = 0;
    auto test = [&](bool ok, const char* label) {
        char msg[100];
        std::snprintf(msg, sizeof msg, "terminal %03d: %s", ++count, label);
        check(ok, msg);
    };

    // 1–48. Click the real button with no space, one byte missing,
    // exactly enough space, and one byte to spare. Drain, then retry a
    // rejected line. The SCC must see exactly one copy, including the CR.
    GuiSerialState state;
    state.showWindow = true;
    auto& port = state.ports[0];
    port.name = "Printer";
    port.requested = "terminal";
    state.ports[1].name = "Modem";
    auto draw = [&] { drawSerialWindow(state); };
    const std::string lines[] = {"AT", "AT&F", "a\tb", "\xC3\xA9\xE2\x82\xAC",
                                 std::string(254,'x'), std::string(255,'z')};
    for (const auto& line : lines) for (bool cr : {false,true}) {
        const auto bytes = line + (cr ? "\r" : "");
        for (size_t room : {size_t(0),bytes.size()-1,bytes.size(),bytes.size()+1}) {
            port.terminal = std::make_shared<SerialTerminal>(true);
            auto& term = *port.terminal;
            const std::string prior(SerialTerminal::kInputBytes-room,'~');
            term.send(prior);
            port.appendCr = cr;
            port.sendStatus.clear();
            std::snprintf(port.line.data(),port.line.size(),"%s",line.c_str());
            ui.frame(draw);
            ui.frame(draw);
            bool ok = ui.click("Send",draw);
            auto drain = [&] {
                std::string result;
                uint8_t c;
                while (term.takeInput(c)) result += char(c);
                return result;
            };
            std::string received = drain();
            if (room < bytes.size()) {
                ok &= received == prior && port.line.data() == line &&
                      port.sendStatus.find("rejected") != std::string::npos;
                ok &= ui.click("Send",draw);
                received += drain();
            }
            test(ok && received == prior + bytes && !port.line[0] && port.sendStatus.empty(),
                 "line and optional CR delivered once");
        }
    }

    // 49–64. A CR and LF can belong to independent sides of a duplex link.
    for (Dir first : {guest,host}) for (Dir second : {guest,host})
        for (char a : {'\r','\n'}) for (char b : {'\r','\n'}) {
            SerialTerminal t(false);
            t.observe(first,a);
            t.observe(second,b);
            const auto v = t.view();
            const bool pair = first == second && a == '\r' && b == '\n';
            test(v.text == (pair ? "\n" : "\n\n") &&
                 v.fromGuest == unsigned(first == guest) + unsigned(second == guest) &&
                 v.fromGuest + v.toGuest == 2, "duplex line endings");
        }

    // 65–72. Clearing the history starts a new eviction count without
    // changing port totals, transport losses, or bytes waiting for the guest.
    for (bool endpoint : {false,true}) for (int extra : {0,1,2,257}) {
        SerialTerminal t(endpoint);
        t.publish(true,7);
        t.send("test");
        const auto n = SerialTerminal::kLogBytes + extra;
        for (size_t i = 0; i < n; ++i) t.observe(guest,'x');
        const auto old = t.view();
        t.clearLog();
        t.observe(host,'y');
        const auto v = t.view();
        test(old.logDropped == size_t(extra) && old.text.size() == SerialTerminal::kLogBytes &&
             v.text == "y" && !v.logDropped && v.fromGuest == n && v.toGuest == 1 &&
             v.transportDropped == 7 && v.connected && v.pendingInput == (endpoint ? 4u : 0u),
             "clear history preserves port state");
    }

    // 73–88. Drive the real pump with zero to three free receiver slots.
    struct Receiver {
        int channel, space;
        std::string got;
        bool canInjectRxByte(int ch) const { return channel == ch && space > 0; }
        void injectRxByte(int ch, uint8_t c) { if (ch == channel) { got += char(c); --space; } }
    };
    struct Source {
        std::string bytes = "abcd";
        void poll() {}
        bool connected() const { return true; }
        uint64_t bytesDropped() const { return 0; }
        bool readByte(uint8_t& c) {
            if (bytes.empty()) return false;
            c = bytes.front();
            bytes.erase(0,1);
            return true;
        }
    };
    for (int ch : {0,1}) for (bool endpoint : {false,true}) for (int slots : {0,1,2,3}) {
        Receiver rx{ch,slots,{}};
        Source src;
        SerialTerminal t(endpoint);
        const auto sent = t.send("abcd");
        auto pump = [&] { pumpSerialChannel(rx,ch,endpoint ? nullptr : &src,&t); };
        pump();
        auto v = t.view();
        bool ok = sent == (endpoint ? 4u : 0u) && rx.got == std::string("abcd",slots) &&
                  v.text == rx.got && v.toGuest == size_t(slots) &&
                  (endpoint ? v.pendingInput : src.bytes.size()) == size_t(4-slots);
        for (int i = 0; i < 2; ++i) { rx.space = 3; pump(); }
        test(ok && rx.got == "abcd" && t.view().text == "abcd" && !t.view().pendingInput,
             "receiver backpressure and ordered delivery");
    }

    // 89–100. The log renders bytes independently of the host locale.
    for (auto [byte,shown] : {std::pair{0,"\\x00"}, {8,"\\x08"}, {9,"\t"}, {10,"\n"},
            {13,"\n"}, {27,"\\x1B"}, {31,"\\x1F"}, {32," "}, {126,"~"},
            {127,"\\x7F"}, {128,"\\x80"}, {255,"\\xFF"}}) {
        SerialTerminal t(true);
        t.observe(guest,uint8_t(byte));
        test(t.view().text == shown, "control and printable bytes");
    }
    check(count == 100,"serial terminal case count");
}
