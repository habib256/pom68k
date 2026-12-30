// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// NuBus, simplified LLE (docs/LLE_VS_HLE.md § 1.8): 32-bit slot windows
// ($90000000 super-slot, $F9000000 16 MB slot), declaration ROM at the top of
// each populated slot, slot IRQ → VIA2 PA0..5. The guest's own Slot Manager
// and drivers run against the cards; what is not modelled is the bus itself —
// no arbitration, no cycle-exact timeouts.

#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// What a GUI needs from any NuBus video card: a raster surface and its
// size. Cards implement it beside NuBusDevice; the machine lists them in
// slot order (one host window per display).
class NuBusDisplay {
public:
    virtual ~NuBusDisplay() = default;
    virtual void raster(std::vector<uint32_t>& out) = 0;
    virtual int width() const = 0;
    virtual int height() const = 0;
    virtual const char* displayName() const = 0;
};

class NuBusDevice {
public:
    virtual ~NuBusDevice() = default;
    virtual uint8_t  read8(uint32_t slotOff) = 0;
    virtual uint16_t read16(uint32_t slotOff) = 0;
    virtual uint32_t read32(uint32_t slotOff) = 0;
    virtual void write8(uint32_t slotOff, uint8_t v) = 0;
    virtual void write16(uint32_t slotOff, uint16_t v) = 0;
    virtual void write32(uint32_t slotOff, uint32_t v) = 0;
    virtual void tick(int /*cpuCycles*/) {}
    // Cycles until tick() next moves something the machine can see
    virtual int64_t cyclesToNextEvent() const { return INT64_MAX; }
};

class NuBus {
public:
    static constexpr int kFirstSlot = 9;
    static constexpr int kLastSlot  = 14;
    static constexpr uint32_t kSuperSlotSize = 0x10000000;
    static constexpr uint32_t kSlotSize      = 0x01000000;

    using IrqCallback = std::function<void(int slot, bool active)>;

    void setIrqCallback(IrqCallback cb) { irqCb_ = std::move(cb); }

    // Install a card in `slot` (9..14). declRom is the scrambled 32-bit image
    // mirrored at the top of the 16 MB slot (MAME install_declaration_rom).
    // Where the card answers with it: the top of every 1 MB of the slot
    // (`EveryMegabyte`, the Toby/SE-30 cards' historical decode, MAME's
    // mirror_all_mb) or only the top of the 16 MB slot (`TopOfSlot`, MAME's
    // default — a card such as the Display Card 8•24 has VRAM where the
    // mirrors would land).
    enum class DeclWindow : uint8_t { EveryMegabyte, TopOfSlot };
    void installCard(int slot, NuBusDevice* dev,
                     const std::vector<uint8_t>& declRom,
                     DeclWindow window = DeclWindow::EveryMegabyte);

    bool hasCard(int slot) const;
    uint32_t slotBase(int slot) const;
    uint32_t superSlotBase(int slot) const;

    uint8_t  read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    uint32_t read32(uint32_t addr);
    void write8(uint32_t addr, uint8_t v);
    void write16(uint32_t addr, uint16_t v);
    void write32(uint32_t addr, uint32_t v);

    void setSlotIrq(int slot, bool active);
    void tick(int cpuCycles);
    int64_t cyclesToNextEvent() const;
    const std::vector<uint8_t>& declRom(int slot) const;

    // ── Save states (SaveState.h contract) ──────────────────────────────
    // Only the live IRQ lines travel. The cards themselves (device
    // pointers) and their declaration ROMs are machine construction; each
    // stateful card (TobyVideo) is serialized by the machine that owns it.
    template <class Ar> void visit(Ar& ar) {
        for (auto& s : slots_) ar(s.irq);
    }

private:
    struct Slot {
        NuBusDevice* dev = nullptr;
        std::vector<uint8_t> declRom;
        DeclWindow window = DeclWindow::EveryMegabyte;
        bool irq = false;
    };
    Slot slots_[kLastSlot + 1];
    IrqCallback irqCb_;
    bool decode(uint32_t addr, int& slot, uint32_t& off, bool super) const;
    uint8_t readDecl8(int slot, uint32_t off) const;
    bool inDeclWindow(int slot, uint32_t off) const;
};
