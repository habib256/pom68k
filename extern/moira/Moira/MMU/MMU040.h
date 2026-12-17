// -----------------------------------------------------------------------------
// This file is part of Moira - A Motorola 68k emulator
//
// Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
// Published under the terms of the MIT License
// -----------------------------------------------------------------------------

#pragma once

#include "../MoiraTypes.h"
#include <optional>
#include <utility>

namespace MOIRA_NAMESPACE {

/// An entry of the address translation cache of the 68040
struct Atc040Entry {

    u32 logical;            ///< Logical page address
    u32 physical;           ///< Physical page address
    bool super;             ///< Supervisor space (FC2)
    bool valid;             ///<
    u32 status;             ///< Page attributes in MMUSR layout (G, U1, U0, S, CM, M, W, R)
};

/* Geometry of the address translation caches (MC68040UM 3.3). Each ATC is a
 * four-way set-associative cache with 16 sets. The set is selected by the four
 * logical address bits above the page offset. The entries of set s are stored
 * in lines 4s to 4s + 3.
 */
static constexpr int ATC040_SETS                = 16;
static constexpr int ATC040_WAYS                = 4;
static constexpr int ATC040_ENTRIES             = ATC040_SETS * ATC040_WAYS;

/// MMUSR bit: bus error
static constexpr u32 MMUSR040_BUS_ERROR         = 1 << 11;
/// MMUSR bit: global page
static constexpr u32 MMUSR040_GLOBAL            = 1 << 10;
/// MMUSR bit: user page attribute 1
static constexpr u32 MMUSR040_U1                = 1 << 9;
/// MMUSR bit: user page attribute 0
static constexpr u32 MMUSR040_U0                = 1 << 8;
/// MMUSR bit: supervisor only
static constexpr u32 MMUSR040_SUPERVISOR_ONLY   = 1 << 7;
/// MMUSR mask: cache mode
static constexpr u32 MMUSR040_CM                = 3 << 5;
/// MMUSR bit: page modified
static constexpr u32 MMUSR040_MODIFIED          = 1 << 4;
/// MMUSR bit: write protected
static constexpr u32 MMUSR040_WRITE_PROTECTED   = 1 << 2;
/// MMUSR bit: access matches a transparent translation register
static constexpr u32 MMUSR040_TRANSPARENT       = 1 << 1;
/// MMUSR bit: page is resident
static constexpr u32 MMUSR040_RESIDENT          = 1 << 0;

/// Mask of the page descriptor bits that are copied into the status register
static constexpr u32 MMUSR040_PAGE_BITS         = 0x7F5;

/// Translation control register bit: enable address translation
static constexpr u32 TC040_ENABLE               = 1 << 15;
/// Translation control register bit: 8 KB pages (4 KB if cleared)
static constexpr u32 TC040_PAGE_8K              = 1 << 14;

/** Memory management unit of the 68040
 *
 * This class is used through the MMU wrapper class (see MMU.h). The 68040
 * walks a fixed three-level table structure and owns two address translation
 * caches, one for instruction fetches and one for data accesses.
 */
class MMU040 {

    // The CPU this MMU belongs to
    class Moira &moira;

    // Set while peek() walks the tables. Descriptors are read with read16Dasm()
    // instead of the bus, and the U and M bits are not written back.
    mutable bool peeking = false;

public:

    /// User root pointer
    u32 urp = 0;
    /// Supervisor root pointer
    u32 srp = 0;

    /// Translation control register
    u32 tc = 0;

    /// Instruction transparent translation register 0
    u32 itt0 = 0;
    /// Instruction transparent translation register 1
    u32 itt1 = 0;
    /// Data transparent translation register 0
    u32 dtt0 = 0;
    /// Data transparent translation register 1
    u32 dtt1 = 0;

    /// MMU Status register
    u32 mmusr = 0;

    /// Address translation cache for instruction fetches
    Atc040Entry iatc[ATC040_ENTRIES] = { };
    /// Address translation cache for data accesses
    Atc040Entry datc[ATC040_ENTRIES] = { };

    /// Replacement counters of the instruction ATC and the data ATC. The 2-bit
    /// counter is incremented for each ATC access and selects the entry that is
    /// replaced when all entries of a set are valid (MC68040UM 3.3).
    u8 icounter = 0;
    u8 dcounter = 0;

    /// Changes whenever the translation of an instruction fetch may change:
    /// a write to TC, ITT0 or ITT1, a new entry in the instruction ATC, a flush
    /// of the ATCs, or a reset. A new root pointer does not change it: the ATC
    /// entries stay valid until they are flushed (MC68040UM 3.1.1). The value
    /// has no meaning of its own, and it is not part of a snapshot. It tells
    /// the CPU whether a translation it has kept is still the one the MMU
    /// would return (see FetchWindow).
    u32 epoch = 0;
    /// Changes whenever the translation of a data access may change: a write
    /// to TC (which flushes), DTT0 or DTT1, a new entry in the data ATC, a
    /// flush of the ATCs, a reset, or a state passed to or from an archive.
    /// Like epoch, it has no meaning of its own and is not part of a snapshot.
    /// It tells the host whether a data translation it has kept, and the ATC
    /// entry it came from, are still what the MMU holds.
    u32 depoch = 0;


    //
    // Constructing
    //

public:

    MMU040(Moira &ref) : moira(ref) { reset(); }

    /// Initializes all registers and invalidates the ATCs
    void reset();

    /// Passes the state to an archive (see MoiraSerialization.h)
    template <class A> void serialize(A &ar)
    {
        depoch++;   // a restored state replaces the ATCs
        ar << urp << srp << tc << itt0 << itt1 << dtt0 << dtt1 << mmusr << icounter << dcounter;
        for (auto *atc : { iatc, datc }) {
            for (int i = 0; i < ATC040_ENTRIES; i++) {
                auto &e = atc[i];
                ar << e.logical << e.physical << e.super << e.valid << e.status;
            }
        }
    }


    //
    // Configuring
    //

public:

    /// Indicates whether address translation is active
    bool isEnabled() const { return tc & TC040_ENABLE; }

    /// Sets the translation control register
    void setTC(u32 value);
    /// Sets instruction transparent translation register 0
    void setITT0(u32 value);
    /// Sets instruction transparent translation register 1
    void setITT1(u32 value);
    /// Sets data transparent translation register 0
    void setDTT0(u32 value);
    /// Sets data transparent translation register 1
    void setDTT1(u32 value);


    //
    // Translating
    //

public:

    /// Returns the page size mask as defined in the translation control register
    u32 pageMask() const { return (tc & TC040_PAGE_8K) ? 0x1FFF : 0xFFF; }

    /// Checks whether an access matches one of the transparent translation registers
    bool testTT(u32 addr, u8 fc, bool write) const;

    /// Translates a logical address to a physical address. If 'ci' is provided,
    /// it is set if the access must bypass the on-chip caches. ATC hits are
    /// handled inline, everything else by translateSlow().
    std::optional<u32> translate(u32 addr, u8 fc, bool write, bool *ci = nullptr);

    /// Translates an address like translate(), but without side effects: The ATC
    /// is not changed, the U and M bits are not set, and the descriptors are read
    /// with read16Dasm(). Returns std::nullopt if the access would cause a bus error.
    std::optional<u32> peek(u32 addr, u8 fc, bool write = false) const;

    /// Creates an ATC entry for a logical address and returns the MMUSR value (PTEST)
    u32 test(u32 addr, u8 fc, bool write);


    //
    // Managing the address translation caches
    //

public:

    /// Searches the ATC without side effects. Returns the matching entry, if any.
    Atc040Entry *atcFind(u32 addr, u8 fc);
    const Atc040Entry *atcFind(u32 addr, u8 fc) const;

    /// Creates an ATC entry and returns it. If 'line' is given, this entry is
    /// overwritten. Otherwise, the first invalid entry of the set is taken or,
    /// if all are valid, the entry the replacement counter points to.
    Atc040Entry &atcInsert(u32 addr, u8 fc, u32 physical, u32 status, Atc040Entry *line = nullptr);

    /// Counts an ATC access (advances the replacement counter)
    void atcAccess(u8 fc) { auto &c = counter(fc); c = (c + 1) & 3; }

    /// Invalidates all ATC entries
    void atcFlush();
    /// Invalidates all ATC entries. Global entries are only affected if `global` is set.
    void atcFlush(bool global);
    /// Invalidates the ATC entries of a page. Global entries are only affected if `global` is set.
    void atcFlushPage(u32 addr, bool super, bool global);

private:

    // Returns the ATC that serves an access
    Atc040Entry *atc(u8 fc) { return (fc & 3) == 2 ? iatc : datc; }
    const Atc040Entry *atc(u8 fc) const { return (fc & 3) == 2 ? iatc : datc; }

    // Returns the replacement counter of the ATC that serves an access
    u8 &counter(u8 fc) { return (fc & 3) == 2 ? icounter : dcounter; }

    // Returns the first line of the set a logical address belongs to
    int atcSet(u32 addr) const { return int((addr >> ((tc & TC040_PAGE_8K) ? 13 : 12)) & 0xF) * ATC040_WAYS; }

    // Handles everything translate() does not handle inline
    std::optional<u32> translateSlow(u32 addr, u8 fc, bool write, bool *ci, Atc040Entry *hit);

    // Checks whether an access matches a single transparent translation register
    enum class TTResult { NO_MATCH, MATCH, NO_WRITE };
    static TTResult testTT(u32 ttx, u32 addr, bool super, bool write)
    {
        // Disabled registers are by far the most common case
        if (!(ttx & 0x8000)) return TTResult::NO_MATCH;

        u32 addrBase = ttx >> 24;
        u32 addrMask = (ttx >> 16) & 0xFF;
        bool sIgnore = ttx & (1 << 14);
        bool sSuper  = ttx & (1 << 13);

        if ((addr >> 24 | addrMask) != (addrBase | addrMask)) return TTResult::NO_MATCH;
        if (!sIgnore && super != sSuper) return TTResult::NO_MATCH;
        return (write && (ttx & (1 << 2))) ? TTResult::NO_WRITE : TTResult::MATCH;
    }

    // Walks the translation tables
    u32 walk(u32 addr, bool super, bool write, u32 &status);

    // Reads a descriptor (with read16Dasm() while peeking)
    u32 readDescriptor(u32 addr) const;
};

inline const Atc040Entry *
MMU040::atcFind(u32 addr, u8 fc) const
{
    u32 page = addr & ~pageMask();
    bool super = fc & 4;
    auto *set = atc(fc) + atcSet(addr);

    // An address is mapped by at most one entry
    for (int i = 0; i < ATC040_WAYS; i++) {
        if (set[i].valid && set[i].logical == page && set[i].super == super) return &set[i];
    }
    return nullptr;
}

inline Atc040Entry *
MMU040::atcFind(u32 addr, u8 fc)
{
    return const_cast<Atc040Entry *>(std::as_const(*this).atcFind(addr, fc));
}

inline std::optional<u32>
MMU040::translate(u32 addr, u8 fc, bool write, bool *ci)
{
    /* The common case is handled here, inline: no transparent translation
     * applies and the ATC holds a usable entry. Everything else (CPU space,
     * transparent translation, misses, faults, and the first write to an
     * unmodified page) is left to translateSlow().
     */
    if (fc != 7) {

        bool super = fc & 4;
        bool data  = (fc & 3) != 2;

        if (testTT(data ? dtt0 : itt0, addr, super, write) == TTResult::NO_MATCH &&
            testTT(data ? dtt1 : itt1, addr, super, write) == TTResult::NO_MATCH) {

            atcAccess(fc);
            auto *e = atcFind(addr, fc);

            if (e) {

                u32 st = e->status;
                bool fault = !(st & MMUSR040_RESIDENT) ||
                             (write && (st & MMUSR040_WRITE_PROTECTED)) ||
                             (!super && (st & MMUSR040_SUPERVISOR_ONLY));
                bool setM = write && !(st & MMUSR040_MODIFIED);

                if (!fault && !setM) {

                    if (ci) *ci = st & 0x40;
                    return e->physical | (addr & pageMask());
                }
            }
            return translateSlow(addr, fc, write, ci, e);
        }
    }
    return translateSlow(addr, fc, write, ci, nullptr);
}

}
