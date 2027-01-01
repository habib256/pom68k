#pragma once
#include "GuiDebuggerWindow.h"
#include "DebugHistory.h"
#include <cstdio>
#include <fstream>
#include <iterator>

template<class Check>
void debuggerInputCases(Check check) {
    using namespace pom68k::gui;
    int cases = 0;
    auto test = [&](bool ok, const std::string& label) {
        ++cases;
        check(ok, label.c_str());
    };
    for (auto v : {"$0x10", "0x0X12", "0X0xAB", "$0X0", "000000000", "$000000001",
                   "0x000000000", "FFFFFFFFF", "0x", "$", "+1", "12 34"})
        test(!parseGuestAddress(v), std::string("invalid address ") + v);
    for (auto v : {"$FF$", "$$FF", "AA,,BB", "AA, ,BB", ",AA", "BB,", "$ 12", "AA$,BB",
                   "AA$$BB", ",$AA", "AA,$", "$,00", "AB,  ", "0", "A,B", "AA 1"})
        test(!parseHexBytes(v), std::string("invalid bytes ") + v);
    test(parseGuestAddress("  $FFFFFFFF ") == UINT32_MAX, "highest address");
    test(parseGuestAddress("0X00aB") == 171, "mixed case address");
    test(parseGuestAddress("0") == 0, "zero address");
    const std::vector<uint8_t> data{0x12, 0x34};
    test(parseHexBytes("  $12, $34 ") == data, "comma and dollar");
    test(parseHexBytes("1234") == data, "compact bytes");
    test(parseHexBytes("12\t34") == data, "tab between bytes");

    const auto limit = pom68k::dbg::kMaxEditBytes;
    const GuiDebuggerState state;
    const std::string full(limit * 2, 'F');
    test(parseHexBytes(full.c_str()) == std::vector<uint8_t>(limit, 255), "maximum byte edit");
    test(!parseHexBytes((full + "00").c_str()), "overlong byte edit");
    test(state.pokeBytes.size() > full.size(), "field fits maximum compact byte edit");
    test(state.pokeBytes.size() >= 4 * limit, "field fits maximum $xx list");
    test(state.editValue.size() > 16, "field fits full CRP and SRP");
    test(state.editValue.size() > 18, "field fits prefixed 64-bit register");
    check(cases == 40, "40 debugger input scenarios");
}

template<class Check>
void debuggerHistoryCases(pom68k::dbg::Target& target, Check check) {
    using namespace pom68k::dbg;
    const std::string path = "gui_windows_test.history";
    std::string why;
    int cases = 0;
    auto test = [&](bool ok, const std::string& label) {
        ++cases;
        check(ok, label.c_str());
    };
    auto contents = [&]() {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    auto reject = [&](IdentityNotes notes, std::string model, const std::string& name) {
        std::ofstream(path, std::ios::binary) << "previous";
        why.clear();
        test(!exportHistory(path, notes, model, target, why) && !why.empty() &&
             contents() == "previous", "preserve history / " + name);
    };
    for (auto key : {"", "two words", "a\tb", "a\nb", "a\rb", "instructions",
                     "exceptions", "model"})
        reject({{key, "value"}}, "68040", std::string("key [") + key + "]");
    for (char c : {'\n', '\r', '\0'}) {
        const auto code = std::to_string(int(c));
        reject({{"media", std::string("disk") + c + "tail"}}, "68040", "media " + code);
        reject({{std::string("ro") + c + "m", "name"}}, "68040", "identity " + code);
        reject({}, std::string("680") + c + "40", "model " + code);
    }
    target.setHistory(true);
    why = "old diagnostic";
    const bool saved = exportHistory(path, {{"media", "A B"}, {"media", "C"}}, "68040", target, why);
    const auto text = contents();
    test(saved && why.empty(), "successful export clears diagnostic");
    test(text.find("# media A B") != text.npos && text.find("# media C") != text.npos &&
         text.find("39997 dropped") != text.npos, "repeated media and overflow count");
    test(!exportHistory(path + char(0) + ".txt", {}, "68040", target, why) &&
         !why.empty() && contents() == text, "embedded NUL cannot shorten export path");
    std::remove(path.c_str());
    check(cases == 20, "20 history scenarios");
}
