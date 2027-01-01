// Numbered cases 1–82. Cases 83–100 use the independent MOOF fixture.
#pragma once
#include "FloppyFileImage.h"
#include <array>
#include <sstream>

static void floppyBoundaryCases() {
    using Bytes = std::vector<uint8_t>;
    int id = 0;
    auto test = [&](bool ok, int kib, const char* label) {
        std::printf("%s floppy-%03d %d KiB %s\n", ok ? "ok" : "FAIL", ++id, kib, label);
        fails += !ok;
    };
    for (int kib : {400, 800, 1440}) {
        const size_t size = size_t(kib) * 1024;
        const int head = kib == 400 ? 0 : 1;
        const int last = kib == 1440 ? 17 : 7;
        Bytes data(size);
        data.front() = 1;
        data.back() = 2;
        SonyDrive drive;
        CHECK(drive.insertImage(data), "boundary fixture inserted");
        auto invalid = [&](int t, int h, int s) {
            std::array<uint8_t, 512> buf;
            buf.fill(0xcc);
            const auto before = buf;
            const bool read = drive.readSector(t, h, s, buf.data());
            const bool wrote = drive.writeSector(t, h, s, buf.data());
            return !read && !wrote && buf == before && !drive.dirty();
        };
        test(invalid(-1, 0, 0), kib, "negative cylinder");
        test(invalid(80, 0, 0), kib, "past last cylinder");
        test(invalid(1, -1, 0), kib, "negative head on second cylinder");
        test(invalid(0, head + 1, 0), kib, "head beyond geometry");
        test(invalid(1, 2, 0), kib, "head two cannot alias another sector");
        test(invalid(0, 0, -1), kib, "negative sector");
        test(invalid(0, 0, kib == 1440 ? 18 : 12), kib, "first zone limit");
        test(invalid(79, head, last + 1), kib, "last zone limit");
        uint8_t sector[512]{};
        test(drive.readSector(0, 0, 0, sector) && sector[0] == 1, kib, "first byte");
        test(drive.readSector(79, head, last, sector) && sector[511] == 2, kib, "last byte");

        FloppyFileImage image;
        Bytes tags;
        auto raw = data;
        raw[82] = 1;
        dc42::put32(raw.data() + 64, 409600);
        const auto original = raw;
        test(image.unpack(raw, tags, "disk.dsk") && !image.wrapped() && raw == original,
             kib, "raw boot bytes resemble Disk Copy");
        Bytes dc(84, 0);
        dc[82] = 1;
        dc42::put32(dc.data() + 64, uint32_t(size));
        dc.insert(dc.end(), data.begin(), data.end());
        auto valid = [&](Bytes bytes) {
            return image.unpack(bytes, tags, "disk.image") && image.wrapped() &&
                   bytes == data && tags.empty();
        };
        test(valid(dc), kib, "tagless Disk Copy");
        auto other = dc;
        other[0] = 2;
        other[2] = 1;
        other[3] = 144;
        test(valid(other), kib, "Disk Copy name resembles DART");
        auto refused = [&](Bytes bytes) {
            const auto before = bytes;
            return !image.unpack(bytes, tags, "disk.image") && bytes == before;
        };
        other = dc;
        other.push_back(1);
        test(refused(other), kib, "undeclared trailer would disappear on save");
        other = dc;
        other.pop_back();
        test(refused(other), kib, "missing final data byte");
        other = dc;
        dc42::put32(other.data() + 64, 0);
        test(refused(other), kib, "empty data declaration");
        dc42::put32(other.data() + 64, uint32_t(size - 1));
        other.pop_back();
        test(refused(other), kib, "non-sector-aligned geometry");
        other = dc;
        dc42::put32(other.data() + 68, 12);
        other.resize(other.size() + 12);
        test(refused(other), kib, "one tag for a full disk");

        const Bytes physical(kib == 1440 ? 0 : size / 512 * 12, 0x5a);
        std::ostringstream stream(std::ios::binary);
        CHECK(dart::write(stream, data, physical), "DART boundary fixture");
        const auto text = stream.str();
        const Bytes archive(text.begin(), text.end());
        other = archive;
        test(image.unpack(other, tags, "disk.DaRt") && other == data && tags == physical,
             kib, "mixed-case DART round trip");
        auto badDart = [&](Bytes bytes) {
            const auto before = bytes;
            return !image.unpack(bytes, tags, "disk.dart") && bytes == before;
        };
        other = archive;
        other[1] = kib == 1440 ? 1 : 16;
        test(badDart(other), kib, "DART media class mismatch");
        other = archive;
        other[4] = other[5] = 0;
        test(badDart(other), kib, "missing first DART block");
        other = archive;
        other[0] = 3;
        test(badDart(other), kib, "unknown DART encoding");
        other = archive;
        other.pop_back();
        test(badDart(other), kib, "short final DART block");
        other = archive;
        other.push_back(0);
        test(badDart(other), kib, "extra DART byte");
    }
    const std::string path = "floppy_boundary_tmp.dsk";
    const Bytes disk(409600);
    uint8_t sector[512]{0x42};
    SonyDrive drive;
    auto saved = [&] {
        auto expected = disk;
        expected[0] = 0x42;
        return readAll(path) == expected;
    };
    writeAll(path, disk);
    drive.setWriteBack(true);
    CHECK(drive.insert(path) && drive.writeSector(0, 0, 0, sector), "dirty backing");
    test(!drive.insertImage({1}) && drive.dirty(), 400, "bad memory replacement");
    test(drive.insertImage(disk) && saved(), 400, "memory swap saves outgoing file");
    writeAll(path, disk);
    CHECK(drive.insert(path) && drive.writeSector(0, 0, 0, sector), "second dirty backing");
    // Make opening the staging file fail even when the test runs as root.
    const std::string tmp = path + ".tmp";
    if (!std::filesystem::create_directory(tmp)) {
        CHECK(false, "create staging obstruction");
        return;
    }
    test(!drive.flushToFile() && drive.dirty(), 400, "failed flush retains dirty flag");
    test(!drive.insert(path) && drive.dirty(), 400, "failed file swap retains disk");
    test(!drive.insertImage(disk) && drive.dirty(), 400, "failed memory swap retains disk");
    drive.eject();
    test(drive.hasDisk() && drive.dirty(), 400, "failed eject retains disk");
    std::filesystem::remove(tmp);
    test(drive.flushToFile() && saved(), 400, "retry saves original changes");
    drive.eject();
    test(!drive.hasDisk() && drive.backingPath().empty(), 400, "clean eject");
    drive.insertImage(disk);
    drive.setWriteProtected(true);
    test(!drive.writeSector(0, 0, 0, sector) && !drive.dirty(), 400, "protected write");
    test(drive.insertImage(disk) && !drive.isWriteProtected(), 400, "protection belongs to old disk");
    std::remove(path.c_str());
    CHECK(id == 82, "sector media case count");
}
