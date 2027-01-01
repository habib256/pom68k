#pragma once
#include "TextTyping.h"
#include <limits>

template<class Check>
void typingBoundaryCases(Check check) {
    using namespace pom68k;
    constexpr auto us = GuestLayout::Us;
    constexpr auto fr = GuestLayout::FrenchAzerty;
    int cases = 0;
    for (std::string bytes : {
        "\x80", "\xbf", "\xc0\x89", "\xc1\x81", "\xc2", "\xe1", "\xe1\x80",
        "\xf1", "\xf1\x80", "\xf1\x80\x80", "\xe0\x80\x89", "\xe0\x80\x8d",
        "\xe0\x81\x81", "\xe0\x83\xa9", "\xed\xa0\x80", "\xed\xbf\xbf",
        "\xf0\x80\x80\x8a", "\xf0\x80\x81\x81", "\xf0\x80\x83\xa9",
        "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xf7\xbf\xbf\xbf",
        "\xf8\x81\x81", "\xff\x80\x89"}) {
        auto p = planTyping(bytes + "aZ", fr);
        check(p.skipped == bytes.size() && p.characters == 2 && p.steps.size() == 6 &&
              p.unrepresentable == std::vector<std::string>{"\xef\xbf\xbd"},
              ("invalid UTF-8 sample " + std::to_string(++cases)).c_str());
    }
    for (std::string bytes : {"\xc2\x80", "\xdf\xbf", "\xe0\xa0\x80",
                              "\xed\x9f\xbf", "\xf0\x90\x80\x80", "\xf4\x8f\xbf\xbf"}) {
        auto p = planTyping(bytes + bytes, us);
        check(p.skipped == 2 && p.steps.empty() &&
              p.unrepresentable == std::vector<std::string>{bytes},
              ("valid UTF-8 boundary " + std::to_string(++cases)).c_str());
    }
    check(cases == 30, "30 UTF-8 cases");

    // Check both sides of each deadline, including sub-cycle delays.
    auto deadline = [&](long long now, long long hz, long long ticks, const char* label) {
        TextTyper t;
        t.start(planTyping("a", us));
        bool first = t.poll(now, hz).has_value();
        check(first && !t.poll(now + ticks - 1, hz) && t.poll(now + ticks, hz) &&
              !t.active(), label);
    };
    deadline(0, 1, 1, "sub-cycle hold");
    deadline(4, 21, 2, "fractional hold");
    deadline(0, 7833600, 391680, "exact hold");
    deadline(7, 22257, 1113, "round up at odd frequency");
    deadline(0, 1000000000000000LL, 50000000000000LL, "wide product");
    TextTyper t;
    t.start(planTyping("a", us));
    t.start(planTyping("B", us, {1, 2, 17}));
    t.poll(0, 1000000);
    t.poll(50000, 1000000);
    check(!t.poll(50016, 1000000), "appended plan keeps its gap");
    auto shift = t.poll(50017, 1000000);
    check(shift && shift->down && shift->code == guestkbd::kShift, "appended Shift on time");
    t.cancel();
    check(!t.poll(50017, 1000000), "cancel cannot release at same instant");
    auto up = t.poll(50018, 1000000);
    check(up && !up->down && !t.active(), "cancel releases next tick");
    t.start(planTyping("a", us));
    constexpr auto last = std::numeric_limits<long long>::max();
    t.poll(last - 1, 1000000);
    check(!t.poll(last, 1000000), "deadline beyond clock range");
}
