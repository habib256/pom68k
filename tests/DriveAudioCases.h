#pragma once

#include "FloppySound.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>

// Tiny constant PCM fixtures distinguish each mechanical state. Run even
// on builders without the optional sample library or a sound device.
namespace drive_audio_test {
inline void wav(const std::filesystem::path& path, int value, int frames) {
    std::ofstream out(path, std::ios::binary);
    auto le = [&](int v, int bytes) {
        for (int i = 0; i < bytes; ++i) out.put(char(v >> (8 * i)));
    };
    out << "RIFF"; le(36 + 2 * frames, 4);
    out << "WAVEfmt "; le(16, 4); le(1, 2); le(1, 2);
    le(8000, 4); le(16000, 4); le(2, 2); le(16, 2);
    out << "data"; le(2 * frames, 4);
    for (int i = 0; i < frames; ++i) le(value, 2);
}

template<class Check>
void run(Check check) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("pom-drive-audio-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) { check(false, "create WAV fixture"); return; }
    for (auto stem : {"seek_2ms", "seek_6ms", "seek_12ms", "seek_20ms"})
        wav(dir / ("35_" + std::string(stem) + ".wav"), 8192, 3);
    for (auto kind : {"empty", "loaded"}) {
        wav(dir / ("35_spin_start_" + std::string(kind) + ".wav"), 4096, 3);
        wav(dir / ("35_spin_" + std::string(kind) + ".wav"), 16384, 1);
    }
    wav(dir / "35_spin_end.wav", 2048, 2);
    wav(dir / "35_step_1_1.wav", 4096, 3);

    for (int factor : {1, 2, 4, 6}) {
        const int hz = factor * 8000;
        auto test = [&](const char* name, auto probe) {
            FloppySound fx;
            fx.setSampleRate(hz);
            fx.setVolume(1);
            auto render = [&](int frames) {
                std::vector<float> out(frames, 0);
                fx.fillAudioBuffer(out.data(), frames);
                return out;
            };
            check(fx.loadSamples(dir.string(), FloppySound::FormFactor::FF35) &&
                  probe(fx, render), (std::string(name) + " at " + std::to_string(hz)).c_str());
        };
        auto seek = [](auto& fx) { fx.step(1, 1000); fx.step(2, 7000); };
        test("click retains final sample", [&](auto& fx, auto render) {
            fx.click();
            auto out = render(3 * factor + 1);
            return out[3 * factor - 1] == 0.125f * 1.1f && out.back() == 0;
        });
        test("spin-up hands off within buffer", [&](auto& fx, auto render) {
            fx.motor(true, true);
            auto out = render(3 * factor + 2);
            return out[3 * factor - 1] == 0.125f && out[3 * factor] == 0.5f;
        });
        test("one-frame spin loop", [&](auto& fx, auto render) {
            fx.motor(true, false);
            render(10 * factor);
            return render(9) == std::vector<float>(9, 0.5f);
        });
        test("explicit stop deadline", [&](auto& fx, auto render) {
            fx.motor(true, true); fx.motor(false, true);
            auto out = render(hz * 4 / 5 + 1);
            return !fx.audioMotorOn() && out.back() == 0.0625f;
        });
        test("idle motor deadline", [&](auto& fx, auto render) {
            fx.setAutoMotorOff(10); fx.motor(true, false);
            auto out = render(hz / 100 + 1);
            return !fx.audioMotorOn() && out.back() == 0.0625f;
        });
        test("seek lands on timeout", [&](auto& fx, auto render) {
            seek(fx);
            auto out = render(hz / 10 + 1);
            return out[hz / 10 - 1] == 0.25f * 0.9f && out.back() == 0.125f * 0.9f;
        });
        test("mute consumes click", [&](auto& fx, auto render) {
            fx.setMuted(true); fx.click(); render(4 * factor); fx.setMuted(false);
            return render(1)[0] == 0;
        });
        test("mute advances seek", [&](auto& fx, auto render) {
            fx.setMuted(true); seek(fx); render(hz / 5);
            return !fx.audioInSeek();
        });
        test("mute advances spin-down", [&](auto& fx, auto render) {
            fx.setMuted(true); fx.motor(true, true); fx.motor(false, true); render(hz);
            return !fx.audioMotorOn();
        });
        test("reset discards motor", [&](auto& fx, auto render) {
            fx.motor(true, true); render(1); fx.reset();
            return render(1)[0] == 0 && !fx.audioMotorOn();
        });
        test("reset discards click", [&](auto& fx, auto render) {
            fx.click(); render(1); fx.reset();
            return render(1)[0] == 0;
        });
        test("reset clears step cadence", [&](auto& fx, auto render) {
            seek(fx); render(1); fx.reset(); fx.step(1, 1000); render(1);
            return !fx.audioInSeek();
        });
        test("rewound timestamp starts a new gesture", [&](auto& fx, auto render) {
            fx.step(3, 90000); fx.step(2, 1000); render(1);
            return !fx.audioInSeek();
        });
        test("nonfinite gain stays silent", [&](auto& fx, auto render) {
            fx.setVolume(std::numeric_limits<float>::quiet_NaN()); fx.click();
            return render(1)[0] == 0;
        });
        test("stereo mix preserves both channels", [&](auto& fx, auto) {
            fx.motor(true, true);
            std::vector<float> out(2 * 300, 0.25f);
            fx.mixStereo(out.data(), 300);
            return out[0] == 0.375f && out[1] == 0.375f &&
                   out[512] == 0.75f && out[513] == 0.75f;
        });
    }
    fs::remove_all(dir);
}
} // namespace drive_audio_test
