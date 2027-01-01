// POM68K — GPLv3 (see LICENSE)
#pragma once
#include "ScsiDisk.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>

struct CdTransportCases {
    void (*check)(bool,const char*);
    int count = 0;
    using Cmd = std::array<uint8_t,10>;
    std::vector<uint8_t> out;
    void test(bool ok, const char* label) {
        char msg[100];
        std::snprintf(msg,sizeof msg,"transport %03d: %s",++count,label);
        check(ok,msg);
    }
    int send(ScsiDisk& d, Cmd cmd) {
        return d.command(cmd.data(),10,out,{});
    }
    static Cmd play(unsigned at, unsigned end, bool msf = false) {
        if (!msf) return {0x45,0,uint8_t(at>>24),uint8_t(at>>16),uint8_t(at>>8),
                          uint8_t(at),0,uint8_t((end-at)>>8),uint8_t(end-at),0};
        at += 150;
        end += 150;
        return {0x47,0,0,0,uint8_t(at/75),uint8_t(at%75),
                0,uint8_t(end/75),uint8_t(end%75),0};
    }

    // Two audio tracks of 150 sectors each.
    void audio(const char* cue) {
        ScsiDisk d;
        if (!d.openCdrom(cue)) { check(false,"mount audio fixture"); return; }
        // 1–64. Changing allocation length only truncates the position reply.
        for (int state = 0; state < 4; ++state) {
            if (state == 1) send(d,play(151,155));
            if (state == 2) send(d,{0x4B});
            if (state == 3) {
                send(d,{0x4B,0,0,0,0,0,0,0,1});
                d.advanceAudio(100000);
            }
            for (uint8_t fmt : {0,2}) {
                Cmd sub{0x42,fmt,0x40,1,0,0,0,0,16};
                const bool ready = !send(d,sub) && out.size() == 16 &&
                                   d.audioState() == state && out[3] == 12;
                const auto full = out;
                for (uint8_t n : {1,3,4,7,11,15,16,24}) {
                    sub[8] = n;
                    test(ready && !send(d,sub) && out.size() == std::min<size_t>(16,n) &&
                         std::equal(out.begin(),out.end(),full.begin()),
                         "position reply matches the requested prefix");
                }
            }
        }
        // 65–76. Rejected ranges leave the paused play and its position intact.
        struct Range { unsigned start, end; };
        const Range ranges[] = {{299,300},{299,301},{300,301},{301,302},{149,151},{0,300}};
        for (bool msf : {false,true}) {
            for (auto [start,end] : ranges) {
                send(d,play(20,30));
                send(d,{0x4B});
                const int status = send(d,play(start,end,msf));
                d.advanceAudio(5000000);
                test(end <= 300 ? !status && d.audioState() == 3 && d.audioLba() == end
                                : status == 2 && d.audioState() == 2 && d.audioLba() == 20,
                     "exact lead-out, cross-track play or out-of-disc request");
            }
        }
        // 77–88. A fresh PLAY has no fractional cycle debt from the old play.
        for (int64_t hz : {7833600,15667200,16000000,25000000,33000000,40000000}) {
            send(d,play(0,20));
            d.advanceAudioCycles(1,hz);
            send(d,play(10,20));
            const int64_t first = (13334*hz+999999)/1000000;
            d.advanceAudioCycles(first-1,hz);
            test(d.audioLba() == 10,"restart waits for the first sector deadline");
            d.advanceAudioCycles(1,hz);
            test(d.audioLba() == 11,"first sector arrives at the deadline");
        }
    }

    // 89–100. The first 120 sectors are audio, followed by six data sectors.
    void mixed(const char* cue) {
        ScsiDisk d;
        if (!d.openCdrom(cue)) { check(false,"mount mixed fixture"); return; }
        for (bool msf : {false,true}) for (unsigned start : {0u,118u,119u})
            for (unsigned end : {120u,121u}) {
                send(d,play(10,12));
                const int status = send(d,play(start,end,msf));
                if (end == 120) {
                    d.advanceAudio(2000000);
                    test(!status && d.audioLba() == 120 && d.audioState() == 3,
                         "exclusive end at the data boundary");
                } else {
                    const uint8_t sense[] = {3,0,0,0,18,0};
                    test(status == 2 && !d.command(sense,6,out,{}) && out.size() == 18 &&
                         out[2] == 5 && out[12] == 0x64 && d.audioState() == 1 && d.audioLba() == 10,
                         "a data sector inside PLAY preserves the old transport");
                }
            }
        check(count == 100,"CD transport case count");
    }
};
