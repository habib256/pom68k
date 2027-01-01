// Functional ZIP and DEFLATE boundary cases, run by zip_reader_test.
// All archives are local fixtures. The member has four name bytes and
// three data bytes so each record boundary is known independently.
#pragma once
#include <algorithm>
#include <array>

static void zipBoundaryCases() {
    using Bytes = std::vector<std::uint8_t>;
    using namespace testzip;
    const Bytes data{1, 2, 3};
    const auto member = stored("test", data);
    const auto base = make({member});
    constexpr size_t cd = 30 + 4 + 3, end = cd + 46 + 4;
    int id = 0;
    auto test = [&](bool ok, const std::string& name) {
        char label[32];
        std::snprintf(label, sizeof label, "zip-%03d ", ++id);
        check(ok, label + name);
    };
    auto patch = [](Bytes& z, size_t at, unsigned width, std::uint32_t value) {
        for (unsigned i = 0; i < width; ++i) z.at(at + i) = std::uint8_t(value >> (8 * i));
    };
    struct Change { size_t offset; unsigned width; std::uint32_t value; const char* name; };
    auto changed = [&](size_t start, Change c) {
        auto z = base;
        patch(z, start + c.offset, c.width, c.value);
        return z;
    };
    auto badList = [&](const Bytes& z, const char* name) {
        std::vector<zip::Entry> entries(1);
        std::string error;
        test(!zip::listEntries(z, entries, error) && entries.empty() && !error.empty(), name);
    };
    auto badRead = [&](const Bytes& z, const char* name) {
        Bytes out;
        std::string error;
        test(!zip::readMember(z, "test", out, error, 64) && out.empty() && !error.empty(), name);
    };

    // 001–020. End record and declared directory bounds.
    const Change endings[] = {
        {0,4,0,"end signature"}, {4,2,1,"second disk"}, {6,2,1,"directory on another disk"},
        {8,2,0,"empty disk count"}, {8,2,2,"excess disk count"}, {10,2,0,"missing entry"},
        {10,2,2,"extra entry"}, {10,2,65535,"ZIP64 count"}, {12,4,0,"zero directory length"},
        {12,4,45,"short directory header"}, {12,4,46,"no room for name"},
        {12,4,49,"short name extent"}, {12,4,51,"directory reaches end record"},
        {12,4,0xffffffff,"ZIP64 length"}, {16,4,0,"directory at local signature"},
        {16,4,cd-1,"directory one byte early"}, {16,4,cd+1,"directory one byte late"},
        {16,4,end,"directory at end"}, {16,4,0xffffffff,"ZIP64 offset"},
        {20,2,1,"missing comment byte"}
    };
    for (auto c : endings) badList(changed(end, c), c.name);

    // 021–040. Directory records, including failure after one valid entry.
    const Change directory[] = {
        {0,4,0,"directory signature"}, {20,4,0xffffffff,"ZIP64 compressed length"},
        {24,4,0xffffffff,"ZIP64 original length"}, {28,2,3,"unclaimed name byte"},
        {28,2,5,"name extends into end record"}, {28,2,65535,"oversized name"},
        {30,2,1,"extra field reaches end record"}, {30,2,65535,"oversized extra"},
        {32,2,1,"comment reaches end record"}, {32,2,65535,"oversized comment"},
        {34,2,1,"member on second disk"}, {34,2,65535,"ZIP64 disk number"},
        {42,4,0xffffffff,"ZIP64 local offset"}
    };
    for (auto c : directory) badList(changed(cd, c), c.name);
    for (auto c : std::array<Change, 5>{{
        {0,4,0,"second signature"}, {20,4,0xffffffff,"second ZIP64 compressed size"},
        {24,4,0xffffffff,"second ZIP64 size"}, {28,2,65535,"second overlong name"},
        {42,4,0xffffffff,"second ZIP64 offset"}
    }}) {
        auto z = make({member, stored("next", data)});
        patch(z, 2 * cd + 50 + c.offset, c.width, c.value);
        badList(z, c.name);
    }
    auto z = make({member, stored("next", data)});
    patch(z, z.size() - 22 + 8, 4, 0x00010001);
    badList(z, "two directory entries counted as one");
    z = base;
    patch(z, end + 8, 4, 0);
    badList(z, "nonempty directory counted as empty");

    // 041–060. Extraction, metadata agreement and reusable result buffers.
    const Change local[] = {
        {0,4,0,"local signature"}, {6,2,1,"local encryption flag"},
        {6,2,8,"local descriptor flag"}, {8,2,8,"local method mismatch"},
        {8,2,12,"unsupported local method"}, {14,4,0,"local CRC missing"},
        {14,4,1,"local CRC mismatch"}, {18,4,2,"local compressed size short"},
        {18,4,4,"local compressed size long"}, {22,4,2,"local size short"},
        {22,4,4,"local size long"}, {26,2,65535,"local name overrun"},
        {28,2,65535,"local extra overrun"}, {34,1,42,"stored data changed"}
    };
    for (auto c : local) badRead(changed(0, c), c.name);
    badRead(changed(cd, {8,2,8,""}), "central descriptor flag");
    badRead(changed(cd, {42,4,cd,""}), "local offset at directory");
    badRead(changed(cd, {42,4,0xfffffffe,""}), "local offset beyond archive");
    for (const auto& pair : {std::pair{base, "missing"}, std::pair{Bytes{}, "empty"},
                             std::pair{make({}), "no entries"}}) {
        Bytes out = data;
        std::string error;
        test(!zip::readMember(pair.first, pair.second, out, error, 64) &&
             out.empty() && !error.empty(), std::string("clear result on ") + pair.second);
    }

    // 061–080. Stored, fixed and dynamic DEFLATE. Never expose a prefix
    // of an incomplete result, even if a whole block was already decoded.
    auto badStream = [&](Bytes stream, size_t cap, const std::string& label) {
        Bytes out = data;
        std::string error;
        test(!zip::inflate(stream.data(), stream.size(), out, cap, error) &&
             out.empty() && !error.empty(), label);
    };
    for (auto input : {&kStored, &kFixed, &kDynamic}) {
        const std::string kind = input == &kStored ? "stored" : input == &kFixed ? "fixed" : "dynamic";
        badStream(*input, 0, kind + " zero cap");
        badStream(*input, 1, kind + " one-byte cap");
        badStream(Bytes(input->begin(), input->end()-1), 20000, kind + " missing final byte");
        auto extra = *input;
        extra.push_back(0);
        badStream(extra, 20000, kind + " trailing byte");
        extra = *input;
        extra.insert(extra.end(), {3, 0});
        badStream(extra, 20000, kind + " second stream after final block");
    }
    badStream({}, 10, "missing block");
    badStream({1,1,0,0,0,42}, 10, "stored complement mismatch");
    badStream({1,1,0,254,255}, 10, "missing stored byte");
    badStream({0,1,0,254,255,42}, 10, "missing final block");
    badStream({0,1,0,254,255,42,7}, 10, "reserved block after valid data");

    // 081–100. Valid variants that must still round-trip.
    auto good = [&](const Bytes& archive, const std::string& name, const Bytes& expected,
                    const std::string& label) {
        Bytes out;
        std::string error;
        test(zip::readMember(archive, name, out, error, expected.size()) &&
             out == expected, label);
    };
    good(base, "test", data, "exact stored cap");
    good(make({stored("empty", {})}), "empty", {}, "empty member");
    good(make({stored("dir/", {})}), "dir/", {}, "directory member");
    good(make({stored("dir/a", data)}), "dir/a", data, "nested member");
    good(make({member, stored("last", {4})}), "last", {4}, "last member");
    good(make({member, stored("test", {4})}), "test", data, "first duplicate wins");
    for (unsigned length : {1u, 22u, 65535u}) {
        z = base;
        patch(z, end + 20, 2, length);
        z.resize(z.size() + length, 'a');
        good(z, "test", data, "archive comment " + std::to_string(length));
    }
    z = base;
    patch(z, cd + 32, 2, 2);
    patch(z, end + 12, 4, 52);
    z.insert(z.begin()+end, {'o','k'});
    good(z, "test", data, "member comment");
    z = base;
    patch(z, cd + 30, 2, 4);
    patch(z, end + 12, 4, 54);
    z.insert(z.begin()+end, {42,0,0,0});
    good(z, "test", data, "central extra only");
    z = base;
    patch(z, 28, 2, 4);
    patch(z, end + 16, 4, cd+4);
    z.insert(z.begin()+34, {42,0,0,0});
    good(z, "test", data, "local extra only");
    for (bool signature : {false,true}) {
        z = base;
        z[6] = z[cd+8] = 8;
        Bytes descriptor;
        if (signature) put32(descriptor, 0x08074b50);
        descriptor.insert(descriptor.end(), z.begin()+14, z.begin()+26);
        std::fill(z.begin()+14, z.begin()+26, 0);
        patch(z, end+16, 4, std::uint32_t(cd+descriptor.size()));
        z.insert(z.begin()+cd, descriptor.begin(), descriptor.end());
        good(z, "test", data, signature ? "signed descriptor" : "bare descriptor");
        z[cd + descriptor.size() - 1] ^= 1;
        Bytes result;
        std::string err;
        check(!zip::readMember(z, "test", result, err, 64) && result.empty(),
              "a descriptor with the wrong size is refused");
    }
    z = base;
    z[7] = z[cd+9] = 8;
    good(z, "test", data, "UTF-8 flag");
    const auto fox = bytes("The quick brown fox jumps over the lazy dog. The quick brown fox!");
    for (auto input : {&kStored, &kFixed, &kDynamic}) {
        const auto plain = input == &kDynamic ? dynamicText() : fox;
        const Member deflated{"test", *input, 8, std::uint32_t(plain.size()), crc32(plain)};
        good(make({deflated}), "test", plain, input == &kStored ? "stored block" :
             input == &kFixed ? "fixed block" : "dynamic block");
    }
    const Member multi{"test", {0,1,0,254,255,1,1,2,0,253,255,2,3}, 8, 3, crc32(data)};
    good(make({multi}), "test", data, "two stored blocks");
    const Member padded{"test", {249,3,0,252,255,1,2,3}, 8, 3, crc32(data)};
    good(make({padded}), "test", data, "unused alignment bits");
    check(id == 100, "ZIP boundary case count");

    // Check both sides of the optional directory signature exception.
    z = base;
    patch(z, end + 12, 4, 57);
    z.insert(z.begin() + end, {0x50, 0x4b, 0x05, 0x05, 1, 0, 0xaa});
    std::vector<zip::Entry> entries;
    std::string error;
    check(zip::listEntries(z, entries, error) && entries.size() == 1,
          "directory signature record fits its declared extent");
    z[end + 4] = 2;
    check(!zip::listEntries(z, entries, error) && entries.empty(),
          "directory signature cannot extend into end record");
    z = base;
    patch(z, 28, 2, 1);
    Bytes out;
    check(!zip::readMember(z, "test", out, error, 64) &&
          error.find("truncated") != std::string::npos,
          "member stops before directory even with a longer local extra field");
}
