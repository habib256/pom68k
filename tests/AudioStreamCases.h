#pragma once
#include "CdAudioSource.h"
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

namespace audio_stream_test {
template<class Check>
void converter(Check check) {
    for (unsigned hz : {8000, 22257, 44100, 48000}) {
        auto test = [&](bool ok, const char* name) {
            check(ok, (std::string(name) + " at " + std::to_string(hz)).c_str());
        };
        pom68k::HostAudioResampler r;
        auto pair = [&](float a, float b, unsigned multiplier) {
            r.configure(hz, hz * multiplier);
            std::vector<float> out;
            float input[] = {a, b};
            r.pushMono(input, 2, [&](float l, float) { out.push_back(l); return true; });
            return out;
        };
        test(pair(1, 1e-10f, 1).back() == 1e-10f, "small endpoint after loud sample");
        test(std::signbit(pair(1, -0.0f, 1).back()), "signed zero at unity rate");
        const auto peak = std::numeric_limits<float>::max();
        test(pair(-peak, peak, 2) == std::vector<float>{-peak, 0, peak},
             "opposite finite peaks");
        test(pair(-1, 1e-9f, 3).back() == 1e-9f, "exact endpoint after interpolation");
        r.configure(hz, hz * 2);
        int calls = 0;
        float input[] = {1, 2, 3};
        bool full = !r.pushMono(input, 3, [&](float, float) { ++calls; return false; });
        std::vector<float> resumed;
        r.push(4, 4, [&](float l, float) { resumed.push_back(l); return true; });
        test(full && calls == 1 && resumed == std::vector<float>{3.5f, 4},
             "resume after rejected chunk");
    }
}

template<class Check>
void cd(Check check) {
    std::array<uint8_t, 2352> raw{};
    for (int i = 0; i < 588; ++i) raw[4*i+1] = 64;
    for (unsigned hz : {44100, 48000, 88200, 96000}) {
        auto test = [&](bool ok, const char* name) {
            check(ok, (std::string(name) + " at " + std::to_string(hz)).c_str());
        };
        CdAudioSource s;
        s.setSampleRate(hz);
        for (int i = 0; i < 70; ++i) s.cdAudioSector(raw.data());
        const auto expected = 1 + (70ULL * 588 - 1) * hz / 44100;
        test(s.buffered() + s.droppedFrames() == expected, "account for every dropped frame");
        s.cdAudioStopped();
        test(!s.buffered(), "stop flushes saturated ring");
        s.cdAudioSector(raw.data());
        test(s.buffered() == 1 + 587ULL * hz / 44100, "new play starts at phase zero");
        s.setSampleRate(hz + 1);
        test(!s.buffered(), "rate switch retires old frames");
        s.setVolume(std::numeric_limits<float>::quiet_NaN());
        test(s.getVolume() == 0, "invalid CD gain is zero");
    }
}
} // namespace audio_stream_test
