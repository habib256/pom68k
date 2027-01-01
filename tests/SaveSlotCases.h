// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "SaveStateSlot.h"
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>

// Execute every ordered pair of save/restore across five destinations.
// The reference model tracks which RAM marker each file should contain.
template<class Rig, class Check>
void saveSlotCases(Rig& rig, Check check) {
    namespace fs = std::filesystem;
    using Bytes = std::vector<uint8_t>;
    const auto dir = fs::path("slot-cases-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) {
        check(false,"slot","create scratch directory");
        return;
    }
    const std::array<std::string,5> names = {"A","B","new","blocked","invalid"};
    auto path = [&](int i) { return (dir / (names[i] + ".pomss")).string(); };
    const auto blocker = path(3) + ".tmp";
    constexpr uint32_t marker = 0x2000;
    rig.cpu.runCycles(2000); // synthetic Plus ROM clears the overlay
    std::array<Bytes,5> images;
    for (uint8_t i : {1,2,3}) {
        rig.mem.write8(marker,i);
        pom68k::save(rig.mem,rig.cpu,Rig::kKind,images[i]);
    }
    images[4] = {'b','a','d'};
    auto read = [](const std::string& file) {
        std::ifstream in(file,std::ios::binary);
        return Bytes(std::istreambuf_iterator<char>(in), {});
    };

    for (int first = 0; first < 10; ++first) for (int second = 0; second < 10; ++second) {
        SaveStateSlot slot;
        slot.kind = Rig::kKind;
        int files[] = {1,2,0,1,4}; // 0 absent, 4 invalid
        for (int i = 0; i < 5; ++i) {
            if (!files[i]) { fs::remove(path(i)); continue; }
            const auto& data = images[files[i]];
            std::ofstream(path(i),std::ios::binary).write(
                reinterpret_cast<const char*>(data.data()),std::streamsize(data.size()));
        }
        // A directory at the temporary filename cannot be opened for writing.
        fs::create_directory(blocker);
        int ram = 3;
        rig.mem.write8(marker,uint8_t(ram));
        int pending = 0, expected = 0;
        std::string label;
        for (int op : {first,second}) {
            const int i = op / 2;
            const bool load = op % 2;
            label += (load ? "load " : "save ") + names[i] + " ";
            slot.setPath(path(i));
            slot.request(load);
            pending |= load ? 2 : 1;
            if (load && files[i] > 0 && files[i] < 4) {
                ram = files[i];
                expected |= 2;
            } else if (!load && i != 3) {
                files[i] = ram;
                expected |= 1;
            }
        }
        const int queued = slot.pending();
        const int result = slot.apply(rig.mem,rig.cpu);
        bool ok = queued == pending && result == expected && rig.mem.ram()[marker] == ram &&
                  !slot.pending() && !slot.message().empty() && fs::is_directory(blocker) &&
                  slot.apply(rig.mem,rig.cpu) == 0;
        for (int i = 0; i < 5; ++i) {
            ok &= files[i] ? read(path(i)) == images[files[i]] : !fs::exists(path(i));
            if (i != 3) ok &= !fs::exists(path(i) + ".tmp");
        }
        check(ok,"slot",label.c_str());
    }
    fs::remove_all(dir);
}
