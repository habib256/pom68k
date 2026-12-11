// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// ── A bus error while an address-error frame is stacked halts the CPU ──
// [B] MC68040UM-1993 § 8.2.2 (PDF page 221) — "If an address error occurs
// during the exception processing for a bus error, address error, or reset,
// a double bus fault occurs"; § 7.6.3 (PDF page 185) — an access or address
// error during the exception processing sequence is a double bus fault, and
// the processor halts until an external reset (PDF page 26).
//
// Dirk's processException() halts on a bus error raised while a BUS-ERROR
// frame is stacked; queue patch 24 does the same for an ADDRESS-ERROR frame,
// whose BusError used to escape execute() to the host (jit_program_fuzz
// --mmu --mmuprot --mmupage --mmutt, seed 239, on both engines:
// CHANGELOG 2026-12-10 (sixth)). Each model jumps to an odd address with its
// supervisor stack in a region that answers every access with /BERR: the
// address-error frame cannot be written, and the CPU must halt without an
// exception leaving execute().

#include "Moira.h"

#include <cstdio>
#include <vector>

namespace {

class Cpu : public moira::Moira {
public:
    std::vector<moira::u8> mem = std::vector<moira::u8>(1 << 20, 0);
    void w16(moira::u32 a, moira::u16 v) { mem[a] = moira::u8(v >> 8); mem[a + 1] = moira::u8(v); }
    void w32(moira::u32 a, moira::u32 v) { w16(a, moira::u16(v >> 16)); w16(a + 2, moira::u16(v)); }
private:
    // Addresses from $F00000 assert /BERR.
    static void berr(moira::u32 a) { if ((a & 0xFFFFFF) >= 0xF00000) throw moira::BusError(a); }
    moira::u8 read8(moira::u32 a) const override { berr(a); return mem[a & 0xFFFFF]; }
    moira::u16 read16(moira::u32 a) const override {
        berr(a);
        return moira::u16(mem[a & 0xFFFFF] << 8 | mem[(a + 1) & 0xFFFFF]);
    }
    void write8(moira::u32 a, moira::u8 v) const override {
        berr(a);
        const_cast<Cpu*>(this)->mem[a & 0xFFFFF] = v;
    }
    void write16(moira::u32 a, moira::u16 v) const override {
        write8(a, moira::u8(v >> 8)); write8(a + 1, moira::u8(v));
    }
    moira::u32 read32(moira::u32 a) const override {
        return moira::u32(read16(a)) << 16 | read16(a + 2);
    }
    void write32(moira::u32 a, moira::u32 v) const override {
        write16(a, moira::u16(v >> 16)); write16(a + 2, moira::u16(v));
    }
};

bool runModel(moira::CPUModel model, const char* name) {
    Cpu c;
    c.setModel(model);
    c.w32(0, 0x00F00100);              // reset SSP: inside the /BERR region
    c.w32(4, 0x1000);                  // reset PC
    c.w16(0x1000, 0x207C);             // MOVEA.L #$1001,A0
    c.w32(0x1002, 0x1001);
    c.w16(0x1006, 0x4ED0);             // JMP (A0): an odd target, an address error
    c.reset();
    try {
        for (int i = 0; i < 16 && !c.isHalted(); i++) c.execute();
    } catch (const std::exception&) {
        std::printf("FAIL: %s: an exception left execute() (the address-error frame's bus error)\n", name);
        return false;
    }
    if (!c.isHalted()) {
        std::printf("FAIL: %s: not halted after the address-error frame faulted\n", name);
        return false;
    }
    std::printf("ok   %s: halted (double bus fault)\n", name);
    return true;
}

}  // namespace

int main() {
    bool ok = true;
    ok &= runModel(moira::CPUModel::M68000, "68000");
    ok &= runModel(moira::CPUModel::M68010, "68010");
    ok &= runModel(moira::CPUModel::M68020, "68020");
    ok &= runModel(moira::CPUModel::M68030, "68030");
    ok &= runModel(moira::CPUModel::M68LC040, "68LC040");
    ok &= runModel(moira::CPUModel::M68040, "68040");
    std::printf(ok ? "PASS: moira_double_fault_test\n" : "FAIL: moira_double_fault_test\n");
    return ok ? 0 : 1;
}
