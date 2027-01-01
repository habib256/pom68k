// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "ScsiDisk.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <vector>

inline void scsiMediaCases(void (*check)(bool, const char*)) {
    using Bytes = std::vector<uint8_t>;
    int count = 0;
    auto test = [&](bool ok, const char* label) {
        char msg[100];
        std::snprintf(msg, sizeof msg, "SCSI media %03d: %s", ++count, label);
        check(ok, msg);
    };
    auto save = [](const char* name, const Bytes& data) {
        std::ofstream f(name, std::ios::binary);
        f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    };
    Bytes out;
    auto sense = [&](ScsiDisk& target, int key, int asc) {
        const uint8_t cmd[] = {3,0,0,0,18,0};
        return target.command(cmd,6,out,{}) == 0 && out.size() == 18 &&
               out[2] == key && out[12] == asc;
    };

    // 28 cases per device, in order: fixed, removable 512, ISO 2048.
    const char* path = "scsi_media_cases.img";
    for (int kind : {0,1,2}) {
        const int bs = kind == 2 ? 2048 : 512;
        Bytes image(8*bs);
        for (int i = 0; i < 8*bs; ++i) image[i] = uint8_t(i + i/bs);
        if (kind == 1) {
            image[0] = 'E'; image[1] = 'R'; image[2] = 2; image[3] = 0;
        }
        save(path,image);
        auto mount = [&](ScsiDisk& disk) {
            return (kind ? disk.openCdrom(path) : disk.open(path)) &&
                   disk.blocks() == 8 && int(disk.blockSize()) == bs;
        };
        // Full writes on the first and last pairs. Interrupt DATA OUT
        // inside a block and on a block boundary. Check the entire image.
        for (uint8_t op : {0x0A,0x2A,0x2E}) for (int scenario : {0,1,2,3}) {
            ScsiDisk disk;
            const bool mounted = mount(disk);
            const uint8_t at = scenario == 0 ? 0 : 6;
            uint8_t cmd[10] = {op,0,0,0,0,at,0,0,2,0};
            if (op == 0x0A) { cmd[3] = at; cmd[4] = 2; cmd[5] = 0; }
            const int len = op == 0x0A ? 6 : 10;
            Bytes payload(scenario < 2 ? 2*bs : scenario == 2 ? bs : 2*bs-1,0xA5);
            const bool writable = !kind && scenario < 2;
            const int status = disk.command(cmd,len,out,payload);
            const bool result = writable ? status == 0 :
                status == 2 && (kind ? sense(disk,7,0x27) : sense(disk,5,0x1A));
            Bytes expected = image;
            if (writable) std::copy(payload.begin(),payload.end(),expected.begin()+at*bs);
            const uint8_t read[] = {8,0,0,0,8,0};
            const bool intact = disk.command(read,6,out,{}) == 0 && out == expected;
            test(mounted && result && disk.writeBlocks == (writable ? 2 : 0) && intact,
                 "write status, sense, counters and readback");
        }
        ScsiDisk disk;
        if (!mount(disk)) { check(false,"mount verify fixture"); return; }
        for (uint8_t at : {0,3,6}) for (int mode : {0,1,2,3}) {
            const uint8_t cmd[] = {0x2F,uint8_t(mode ? 2 : 0),0,0,0,at,0,0,2,0};
            Bytes data(image.begin()+at*bs,image.begin()+(at+2)*bs);
            if (!mode) data.clear();
            if (mode == 2) data.front() ^= 1;
            if (mode == 3) data.back() ^= 1;
            int status = disk.command(cmd,10,out,data);
            test(out.empty() && disk.writeByteCount(cmd,10) == int(data.size()) &&
                 (mode < 2 ? status == 0 : status == 2 && sense(disk,14,0x1D)),
                 "VERIFY range, match, first or last byte mismatch");
        }
        for (bool ten : {false,true}) for (uint8_t dbd : {0,8}) {
            uint8_t cmd[10] = {uint8_t(ten ? 0x5A : 0x1A),dbd,0x3F};
            cmd[ten ? 8 : 4] = 128;
            const int status = disk.command(cmd,ten ? 10 : 6,out,{});
            test(!status && out.size() >= (ten ? 8u : 4u) &&
                 bool(out[ten ? 3 : 2] & 0x80) == bool(kind) &&
                 out[ten ? 7 : 3] == (dbd ? 0 : 8), "MODE SENSE protection");
        }
    }

    // 85–100. Replace a playing disc through four independent entry points.
    const char* cue = "scsi_media_cases.cue";
    save("scsi_media_cases.bin",Bytes(8*2352,0));
    std::ofstream(cue) << "FILE \"scsi_media_cases.bin\" BINARY\n"
                          "  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n";
    for (int action : {0,1,2,3}) {
        struct Sink : CdAudioSink {
            int stops = 0, sectors = 0;
            void cdAudioStopped() override { ++stops; }
            void cdAudioSector(const uint8_t*) override { ++sectors; }
        } sink;
        ScsiDisk d;
        d.setCdAudioSink(&sink);
        const uint8_t play[] = {0x45,0,0,0,0,0,0,0,6,0};
        const bool started = d.openCdrom(cue) && !d.command(play,10,out,{});
        d.advanceAudio(15000);
        test(started && d.mediumPresent() && d.discLoaded() && sink.sectors == 1,
             "audio-only disc is present");
        if (action == 0) d.eject();
        if (action == 1) d.attachCdromEmpty();
        if (action == 2) d.close();
        if (action == 3) d.open(path);
        d.advanceAudio(20000);
        test(!d.audioState() && !d.audioLba() && sink.stops == 1 && sink.sectors == 1,
             "stop playback and flush exactly once");
        test(!d.trackCount() && d.discLoaded() == (action == 3), "discard previous TOC");
        test(d.present() == (action != 2) && d.cdrom() == (action < 2) &&
             d.blockSize() == (action < 2 ? 2048u : 512u), "replacement personality");
    }
    std::remove(cue);
    std::remove("scsi_media_cases.bin");
    std::remove(path);
    check(count == 100,"SCSI media case count");
}
