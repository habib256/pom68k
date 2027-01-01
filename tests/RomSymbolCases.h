#pragma once
#include "DebugSymbols.h"
#include <cstdio>
#include <fstream>

template<class Check>
void romSymbolCases(Check check) {
    using pom68k::dbg::RomSymbols;
    const char* path = "debug_session_test.symbols";
    const std::string magic = "# POM68K ROM symbols v1\n";
    const std::string sum = "# rom-checksum 000000ab\n";
    const std::string source = "# source Synthetic fixture\n";
    const std::string size = "# size 100\n";
    const std::string window = "# window 1000\n";
    const std::string head = magic + sum + source + size + window;
    const std::string body = "0 Start\nFF End\n";
    RomSymbols table;
    std::string why;
    auto load = [&](const std::string& text) {
        std::ofstream out(path, std::ios::binary);
        out << text;
        out.close();
        return out && table.load(path, 0xab, why);
    };
    int cases = 0;
    auto test = [&](bool ok, const std::string& label) {
        ++cases;
        check(ok, label.c_str());
    };
    why = "previous refusal";
    bool loaded = load(head + body);
    test(loaded && why.empty(), "successful symbol load clears old diagnostic");
    auto reject = [&](std::string text, std::string label) {
        // Start each refusal from a known good table, even on a broken reader.
        const bool ready = load(head + body);
        why.clear();
        test(ready && !load(text) && !why.empty() && table.size() == 2 &&
             table.label(0x10ff) == "End" && table.source() == "Synthetic fixture",
             "refuse and preserve symbols / " + label);
    };
    for (std::string v : {"ab", "00000ab", "0000000ab", "000000ac", "0x0000ab",
                          "000000ag", "000000ab extra", ""})
        reject(magic + "# rom-checksum " + v + "\n" + source + size + window + body,
               "checksum [" + v + "]");
    for (std::string v : {"", "0", "100000000", "-1", "ffg", "0x100", "100 bytes"})
        reject(magic + sum + source + "# size " + v + "\n" + window + body,
               "size [" + v + "]");
    for (std::string v : {"", "xyz", "100000000", "FFFFFF01",
                          "1100 junk", "-1", "1080"})
        reject(head + "# window " + v + "\n" + body, "additional window [" + v + "]");
    for (std::string v : {"100 Past", "FFFFFFFF Far", "1", "0x4 Prefixed",
                          "2 Two extra", "4FZ Invalid", "6 Embedded\rReturn"})
        reject(head + body + v, "record [" + v + "]");
    for (auto v : {magic, sum, source, size, std::string("# size invalid\n")})
        reject(head + v + body, "repeated directive " + v);
    reject(head + body + "10 A" + char(0) + "B", "NUL in name");
    test(load(head + "# window FFFFFF00\n" + body) &&
         table.label(0xffffffff) == "End", "window ends exactly at address limit");
    test(load(head + "# window 1100\n" + body) && table.label(0x1101) == "Start+$1",
         "adjacent ROM mirrors");
    test(load(head + "f0 Late\r\n10 Early") && table.label(0x100f).empty() &&
         table.label(0x10ef) == "Early+$DF", "unsorted offsets, CRLF and final EOF");
    test(load(head + body) && table.label(0x1100).empty() && table.label(0xfff).empty(),
         "both sides outside the window");
    check(cases == 40, "40 ROM symbol scenarios");
    std::remove(path);
}
