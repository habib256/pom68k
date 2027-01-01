#pragma once
#include "InputJournal.h"
#include <fstream>

template<class Check>
void journalBoundaryCases(Check check) {
    using namespace pom68k;
    const char* file = "input_journal_test.boundary";
    auto load = [&](const std::string& body, InputJournal& j, std::string& err) {
        std::ofstream out(file, std::ios::binary);
        out << "# POM68K input journal v1\n" << body;
        out.close();
        return out && loadInputJournal(file, j, err);
    };
    int cases = 0;
    auto reject = [&](std::string body, std::string label) {
        InputJournal j;
        std::string err;
        check(!load(body, j, err) && !err.empty() && j.events.empty() &&
              j.notes.empty() && !j.complete, label.c_str());
        ++cases;
    };
    for (std::string token : {"", "-", "-1", "x", "0x10", "1.5", "1 extra",
                              "9223372036854775808", "-9223372036854775809"}) {
        reject("start " + token, "invalid start [" + token + "]");
        reject("start 0\nend " + token, "invalid end [" + token + "]");
    }
    const std::string start = "start 1\n";
    for (std::string event : {"1key 2 3", "1 key 2-3", "1 key 2 3file",
                              "9223372036854775808 key 0 1", "1 key 2147483648 1",
                              "1 key -2147483649 1", "1 key 1 2147483648",
                              "1 key 1 -2147483649", "1 key 1", "1 unknown 1 1",
                              "1 typetext 0 0", "1 canceltyping 0 0"})
        reject(start + "ev " + event, "invalid event [" + event + "]");
    reject(start + "end 0", "end before start clock");
    reject(start + "ev 3 key 1 0\nend 2", "end before last event");
    reject(start + "end 2\nend 3", "duplicate end");
    reject(start + "end 2\nev 3 key 1 0", "event after end");
    reject(start + "ev 2 key 0 1\nstart 3", "discard partial events");
    reject("profile a\n" + start + "late note", "discard partial notes");
    reject(start + "end 2" + char(0) + "tail", "embedded NUL");
    reject(start + "ev 2 key 0 1\rjunk", "embedded CR");
    reject("media " + std::string(4090, 'a') + "start 1\n", "no split into records");
    InputJournal j;
    std::string err = "old";
    check(load("start 0\r\nev 0 mousemove -2147483648 2147483647  a b\r\n"
               "end 9223372036854775807", j, err) && err.empty() && j.complete &&
          j.endClk == 9223372036854775807LL && j.events.size() == 1 &&
          j.events[0].a == (-2147483647 - 1) && j.events[0].b == 2147483647 &&
          j.events[0].path == " a b", "CRLF, signed bounds, spaces, EOF and error reset");
    check(cases + 1 == 40, "40 journal cases");
    std::remove(file);
}
