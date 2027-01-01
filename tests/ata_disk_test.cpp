// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// The ATA drive, driven through its task file exactly as the Quadra 630's
// ROM driver does: the software-reset pulse, the post-reset signature, the
// Status poll, IDENTIFY DEVICE, then READ and WRITE SECTORS. Asset-free —
// the image is a few sectors built here.
//
// The sequence is not invented: it is what `q630_boot_etalon` was observed
// doing at every boot (CHANGELOG 2026-09-17) — Device Control $0E then $0A,
// 3 994 Status reads, then registers 1-6 for the signature.

#include "AtaDisk.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

static int failures = 0;
static void check(bool ok, const char* what) {
    std::printf("  %-58s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) failures++;
}

static std::vector<uint8_t> snapshot(AtaDisk& disk) {
    std::vector<uint8_t> bytes;
    sav::Writer writer(bytes);
    writer(disk);
    return bytes;
}

static bool restore(AtaDisk& disk, const std::vector<uint8_t>& bytes) {
    sav::Reader reader(bytes.data(), bytes.size());
    reader(disk);
    return reader.ok() && !reader.remaining();
}

static void transfer(AtaDisk& disk, uint8_t command, uint8_t lba, uint8_t count = 1) {
    disk.writeRegister(AtaDisk::kDevice, 0x40);
    disk.writeRegister(AtaDisk::kLbaLow, lba);
    disk.writeRegister(AtaDisk::kLbaMid, 0);
    disk.writeRegister(AtaDisk::kLbaHigh, 0);
    disk.writeRegister(AtaDisk::kSectorCount, count);
    disk.writeRegister(AtaDisk::kCommand, command);
}

static void snapshots() {
    AtaDisk disk, fresh;
    check(disk.open("ata_disk_test.img") && fresh.open("ata_disk_test.img"),
          "snapshot tests open the same unmodified backing medium");
    transfer(disk, 0x20, 3, 2);
    disk.readData();
    const auto reading = snapshot(disk);
    check(restore(fresh, reading) && fresh.irq(),
          "restoring into a fresh drive preserves the pending interrupt");
    bool equal = true;
    for (int i = 1; i < 512; ++i) equal &= disk.readData() == fresh.readData();
    check(equal && !(fresh.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq),
          "a mid-read snapshot resumes both sectors at the saved word");

    const auto beforeWriting = snapshot(disk);
    transfer(disk, 0x30, 2, 2);
    for (int i = 0; i < 19; ++i) disk.writeData(0x1234);
    const auto writing = snapshot(disk);
    for (int i = 19; i < 512; ++i) disk.writeData(0x5678);
    check(restore(fresh, writing), "a partial two-sector write restores");
    for (int i = 19; i < 512; ++i) fresh.writeData(0x5678);
    transfer(disk, 0x20, 2, 2);
    transfer(fresh, 0x20, 2, 2);
    equal = true;
    for (int i = 0; i < 512; ++i) equal &= disk.readData() == fresh.readData();
    check(equal, "resumed PIO writes commit the saved prefix and both sectors");

    const auto written = snapshot(disk);
    check(restore(fresh, written) && snapshot(fresh) == written,
          "dirty sectors replay into a freshly opened base with byte-identical state");
    transfer(disk, 0x30, 2);
    for (int i = 0; i < 256; ++i) disk.writeData(0xEEEE);
    transfer(disk, 0x30, 5);
    for (int i = 0; i < 256; ++i) disk.writeData(0xFFFF);
    check(restore(disk, written), "restoring replays sectors present at snapshot time");
    transfer(disk, 0x20, 2);
    check(disk.readData() == 0x1234, "later overwrites of a saved sector are undone");
    transfer(disk, 0x20, 5);
    check(disk.readData() == 0x5A05, "writes to other sectors after the snapshot are undone");
    check(restore(disk, beforeWriting), "an earlier snapshot can be restored repeatedly");
    transfer(disk, 0x20, 2);
    check(disk.readData() == 0x5A02, "restoring the clean snapshot returns the original medium");

    disk.writeRegister(AtaDisk::kDevice, 3);
    disk.writeRegister(AtaDisk::kSectorCount, 2);
    disk.writeRegister(AtaDisk::kCommand, 0x91);
    const auto geometry = snapshot(disk);
    check(restore(fresh, geometry), "command $91 geometry restores into a fresh drive");
    fresh.writeRegister(AtaDisk::kCommand, 0xEC);
    std::vector<uint16_t> identify(256);
    for (auto& word : identify) word = fresh.readData();
    check(identify[54] == 1 && identify[55] == 4 && identify[56] == 2,
          "IDENTIFY reports the saved current CHS geometry");

    disk.writeRegister(AtaDisk::kCommand, 0xE8);
    for (int i = 0; i < 256; ++i) disk.writeData(0xBEEF);
    const auto buffer = snapshot(disk);
    check(restore(fresh, buffer), "WRITE BUFFER contents survive a snapshot");
    fresh.writeRegister(AtaDisk::kCommand, 0xE4);
    check(fresh.readData() == 0xBEEF, "READ BUFFER returns the saved drive latch");
    auto truncated = buffer;
    truncated.pop_back();
    check(!restore(fresh, truncated), "a truncated ATA snapshot is rejected");
    disk.close();
    check(disk.open("ata_disk_test.img") && restore(disk, beforeWriting),
          "reopening a drive clears the previous medium's write log");
}

// Each case starts with eight known sectors. Two heads and two sectors per
// track make both kinds of CHS carry observable without a large image.
static void adversarialTransfers() {
    using D = AtaDisk;
    int cases = 0;
    auto expect = [&](bool ok, const char* name, unsigned op = 0) {
        ++cases;
        if (!ok) {
            std::printf("  FAIL ATA case %d: %s ($%02X)\n", cases, name, op);
            ++failures;
        }
    };
    auto init = [](D& d) {
        if (!d.open("ata_disk_test.img")) return false;
        d.writeRegister(D::kDevice, 1);
        d.writeRegister(D::kSectorCount, 2);
        d.writeRegister(D::kCommand, 0x91);
        return !(d.readRegister(D::kStatus) & D::kErr);
    };
    struct Request {
        const char* name;
        uint8_t device, sector, mid, high, count;
        int first; // -1 for IDNF
    };
    constexpr Request requests[] = {
        {"sector zero", 0,0,0,0,1,-1},
        {"sector aliases next head", 0,3,0,0,1,-1},
        {"sector aliases next cylinder", 1,3,0,0,1,-1},
        {"head aliases next cylinder", 2,1,0,0,1,-1},
        {"cylinder past end", 0,1,2,0,1,-1},
        {"high cylinder byte", 0,1,0,1,1,-1},
        {"CHS crosses end", 1,2,1,0,2,-1},
        {"LBA past end", 0x40,8,0,0,1,-1},
        {"LBA crosses end", 0x40,6,0,0,3,-1},
        {"zero count means 256", 0x40,0,0,0,0,-1},
        {"maximum LBA", 0x4f,255,255,255,1,-1},
        {"last LBA", 0x40,7,0,0,1,7},
        {"head carry", 0,2,0,0,2,1},
        {"cylinder carry", 1,2,0,0,2,3},
    };
    for (int op : {0x20, 0x21, 0x30, 0x31, 0x40, 0x41}) {
        for (const auto& r : requests) {
            D d;
            bool ok = init(d);
            d.writeRegister(D::kDevice, r.device);
            d.writeRegister(D::kLbaLow, r.sector);
            d.writeRegister(D::kLbaMid, r.mid);
            d.writeRegister(D::kLbaHigh, r.high);
            d.writeRegister(D::kSectorCount, r.count);
            d.writeRegister(D::kCommand, op);
            if (r.first < 0) {
                ok &= d.irq() && (d.readRegister(D::kStatus) & (D::kErr | D::kDrq)) == D::kErr
                    && d.readRegister(D::kError) == D::kIdnf;
                for (int i = 0; i < 256; ++i) d.writeData(0xffff);
                ok &= !d.sectorsRead && !d.sectorsWritten && !d.dirtySectors();
            } else {
                const bool write = (op & 0xf0) == 0x30;
                if (op < 0x40) {
                    for (int i = 0; i < r.count; ++i) {
                        ok &= (d.readRegister(D::kStatus) & D::kDrq) != 0;
                        for (int j = 0; j < 256; ++j) {
                            if (write) d.writeData(0xbe00 + i);
                            else {
                                const int word = d.readData();
                                ok &= word == (j ? (0xa0 + r.first + i) * 257 : 0x5a00 + r.first + i);
                            }
                        }
                        ok &= d.readRegister(D::kSectorCount) == r.count - i - 1;
                    }
                }
                const int last = r.first + r.count - 1;
                ok &= !(d.readRegister(D::kStatus) & (D::kErr | D::kDrq))
                    && !d.readRegister(D::kSectorCount)
                    && d.readRegister(D::kLbaLow) == (r.device & 0x40 ? last : last % 2 + 1)
                    && d.readRegister(D::kDevice) == (r.device & 0x40 ? 0x40 : last / 2 % 2)
                    && d.readRegister(D::kLbaMid) == (r.device & 0x40 ? 0 : last / 4);
                for (int i = 0; i < 8; ++i) {
                    uint8_t bytes[512]{};
                    ok &= d.hostRead(i, bytes);
                    const bool changed = write && i >= r.first && i <= last;
                    ok &= bytes[0] == (changed ? i - r.first : i)
                        && bytes[1] == (changed ? 0xbe : 0x5a);
                }
            }
            expect(ok, r.name, op);
        }
    }

    for (int op : {0x90, 0x91, 0xe7, 0xea, 0xef}) {
        for (bool write : {false, true}) {
            D d;
            bool ok = init(d);
            transfer(d, write ? 0x30 : 0x20, 3, 2);
            if (write) d.writeData(1);
            else d.readData();
            d.writeRegister(D::kCommand, op);
            for (int i = 0; i < 256; ++i) {
                if (write) d.writeData(2);
                else ok &= !d.readData();
            }
            expect(ok && !(d.readRegister(D::kStatus) & D::kDrq)
                   && !d.sectorsWritten && !d.dirtySectors() && d.dataWords == (write ? 0 : 1),
                   write ? "replace partial write" : "replace partial read", op);
        }
    }
    D d;
    bool ok = init(d);
    transfer(d, 0x30, 3);
    d.readData();
    for (int i = 0; i < 256; ++i) d.writeData(i + 1);
    uint8_t bytes[512]{};
    expect(ok && !d.dataWords && d.hostRead(3, bytes) && bytes[0] == 1 && bytes[511] == 1,
           "read during write does not steal a word");
    transfer(d, 0x20, 2);
    transfer(d, 0x30, 4);
    expect(!d.irq(), "first write DRQ clears prior IRQ");
    d.reset();
    transfer(d, 0x20, 2);
    d.writeRegister(D::kDeviceControl, 2);
    expect(!d.irq(), "mask asserted IRQ");
    ok = init(d);
    d.writeRegister(D::kCommand, 0xec);
    expect(ok && d.irq(),
           "reopen clears previous interrupt mask");
    for (int op : {0xec, 0xe4}) {
        ok = init(d);
        transfer(d, 0x20, 5);
        for (int i = 0; i < 256; ++i) d.readData();
        d.writeRegister(D::kLbaLow, 7);
        d.writeRegister(D::kCommand, op);
        for (int i = 0; i < 256; ++i) d.readData();
        expect(ok && d.readRegister(D::kLbaLow) == 7, "non-media read preserves address", op);
    }
    check(cases == 100, "100 ATA boundary and command sequence cases executed");
}

int main() {
    std::printf("ATA: the task file a Quadra 630's ROM driver speaks\n");

    // Eight sectors, each filled with its own number so a mis-addressed
    // read is visible rather than plausible.
    const uint32_t kSectors = 8;
    {
        std::ofstream f("ata_disk_test.img", std::ios::binary);
        for (uint32_t s = 0; s < kSectors; s++) {
            std::vector<uint8_t> sector(512, uint8_t(0xA0 + s));
            sector[0] = uint8_t(s);              // low byte of word 0
            sector[1] = 0x5A;                    // high byte of word 0
            f.write(reinterpret_cast<const char*>(sector.data()), 512);
        }
    }

    AtaDisk bare;
    check(!bare.present(), "a drive with no image is absent");
    check(bare.readRegister(AtaDisk::kStatus) == 0,
          "and reads back 0 — BSY=0, DRDY=0, which is 'no device'");

    AtaDisk ata;
    check(ata.open("ata_disk_test.img"), "a 512-byte-sector image opens");
    check(ata.sectorCount() == kSectors, "all of its sectors are addressable");

    // ── The reset pulse, byte for byte as the guest sends it ────────────
    ata.writeRegister(AtaDisk::kDeviceControl, 0x0E);   // SRST asserted
    ata.writeRegister(AtaDisk::kDeviceControl, 0x0A);   // released
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kBsy) == 0,
          "after SRST the drive is not busy");
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrdy) != 0,
          "and reports DRDY, which is what the Status poll waits for");
    check(ata.readRegister(AtaDisk::kSectorCount) == 1 &&
          ata.readRegister(AtaDisk::kLbaLow) == 1 &&
          ata.readRegister(AtaDisk::kLbaMid) == 0 &&
          ata.readRegister(AtaDisk::kLbaHigh) == 0,
          "the signature is 01 01 00 00: an ATA device, not ATAPI");

    // ── IDENTIFY DEVICE ─────────────────────────────────────────────────
    ata.writeRegister(AtaDisk::kCommand, 0xEC);
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq) != 0,
          "IDENTIFY DEVICE raises DRQ: 256 words are waiting");
    std::vector<uint16_t> id;
    for (int i = 0; i < 256; i++) id.push_back(ata.readData());
    check(id[0] == 0x0040, "word 0 says non-removable ATA device");
    check(id[49] & 0x0200, "word 49 says LBA is supported");
    check((uint32_t(id[61]) << 16 | id[60]) == kSectors,
          "words 60-61 report the real sector count");
    // The model string is byte-swapped pairs, as ATA specifies.
    char model[41] = {};
    for (int i = 0; i < 20; i++) {
        model[i * 2] = char(id[27 + i] >> 8);
        model[i * 2 + 1] = char(id[27 + i] & 0xFF);
    }
    check(std::strncmp(model, "POM68K ATA Disk", 15) == 0,
          "and the model string reads back unswapped");
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq) == 0,
          "DRQ drops once the buffer is drained");

    // ── READ SECTORS ────────────────────────────────────────────────────
    ata.writeRegister(AtaDisk::kDevice, 0x40);          // LBA mode
    ata.writeRegister(AtaDisk::kSectorCount, 1);
    ata.writeRegister(AtaDisk::kLbaLow, 3);
    ata.writeRegister(AtaDisk::kLbaMid, 0);
    ata.writeRegister(AtaDisk::kLbaHigh, 0);
    ata.writeRegister(AtaDisk::kCommand, 0x20);
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq) != 0,
          "READ SECTORS raises DRQ");
    const uint16_t first = ata.readData();
    check((first & 0xFF) == 3 && (first >> 8) == 0x5A,
          "the word carries sector 3, low byte first as ATA orders it");
    for (int i = 1; i < 256; i++) ata.readData();
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq) == 0,
          "and DRQ drops at the end of the sector");

    // Two sectors in one command: the second must follow without a new CDB.
    ata.writeRegister(AtaDisk::kSectorCount, 2);
    ata.writeRegister(AtaDisk::kLbaLow, 5);
    ata.writeRegister(AtaDisk::kCommand, 0x20);
    uint16_t w5 = ata.readData();
    for (int i = 1; i < 256; i++) ata.readData();
    uint16_t w6 = ata.readData();
    for (int i = 1; i < 256; i++) ata.readData();
    check((w5 & 0xFF) == 5 && (w6 & 0xFF) == 6,
          "a two-sector read delivers both, in order");
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq) == 0,
          "then stops asking for more");

    // ── WRITE SECTORS ───────────────────────────────────────────────────
    ata.writeRegister(AtaDisk::kSectorCount, 1);
    ata.writeRegister(AtaDisk::kLbaLow, 7);
    ata.writeRegister(AtaDisk::kCommand, 0x30);
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq) != 0,
          "WRITE SECTORS asks for the data");
    for (int i = 0; i < 256; i++) ata.writeData(uint16_t(0x1234));
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kDrq) == 0,
          "and takes it a sector at a time");
    ata.writeRegister(AtaDisk::kSectorCount, 1);
    ata.writeRegister(AtaDisk::kLbaLow, 7);
    ata.writeRegister(AtaDisk::kCommand, 0x20);
    check(ata.readData() == 0x1234, "what was written reads back");

    // ── Refusals ────────────────────────────────────────────────────────
    ata.writeRegister(AtaDisk::kSectorCount, 1);
    ata.writeRegister(AtaDisk::kLbaLow, uint8_t(kSectors));   // one past the end
    ata.writeRegister(AtaDisk::kCommand, 0x20);
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kErr) != 0 &&
          (ata.readRegister(AtaDisk::kError) & AtaDisk::kIdnf) != 0,
          "a read past the last sector is ID NOT FOUND, not zeroes");
    ata.writeRegister(AtaDisk::kCommand, 0xB0);               // SMART
    check((ata.readRegister(AtaDisk::kStatus) & AtaDisk::kErr) != 0 &&
          (ata.readRegister(AtaDisk::kError) & AtaDisk::kAbrt) != 0,
          "an unsupported command is ABORTED, which is how a driver probes");

    // The counters are what an investigation reads: "the guest issued READ
    // SECTORS" and "the guest actually pulled the bytes" are different
    // claims, and only the second one proves a data path.
    std::printf("  (counters: %ld commands, %ld sectors read, %ld written, "
                "%ld data words)\n", ata.commands, ata.sectorsRead,
                ata.sectorsWritten, ata.dataWords);
    check(ata.dataWords > ata.sectorsRead * 200 && ata.sectorsWritten == 1,
          "the counters distinguish commands issued from data transferred");

    // ── The interrupt line ──────────────────────────────────────────────
    // Device Control bit 1 is nIEN, and it DISABLES interrupts: the $0E/$0A
    // pulse the guest sends keeps it set, so its reset is polled, not
    // interrupt-driven. $08 is bit 3 alone — interrupts enabled.
    ata.writeRegister(AtaDisk::kDeviceControl, 0x08);
    ata.writeRegister(AtaDisk::kSectorCount, 1);
    ata.writeRegister(AtaDisk::kLbaLow, 0);
    ata.writeRegister(AtaDisk::kCommand, 0x20);
    check(ata.irq(), "a completed read raises INTRQ");
    ata.readRegister(AtaDisk::kStatus);
    check(!ata.irq(), "and reading Status clears it");
    ata.writeRegister(AtaDisk::kSectorCount, 1);
    ata.writeRegister(AtaDisk::kLbaLow, 0);
    ata.writeRegister(AtaDisk::kCommand, 0x20);
    ata.readRegister(AtaDisk::kAltStatus);
    check(ata.irq(), "while Alternate Status leaves it asserted");

    adversarialTransfers();
    snapshots();
    std::remove("ata_disk_test.img");
    std::printf(failures ? "FAIL\n" : "PASS\n");
    return failures ? 1 : 0;
}
