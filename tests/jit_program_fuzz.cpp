// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — MIT (see LICENSE-MIT)
//
// Random multi-instruction programs, interpreter against translator.
//
// The SST replays (tests/SstJitLockstep.h) judge the translator one oracle
// vector at a time: one instruction, or a short `steps` chain. This fuzzer
// judges what those vectors cannot reach — blocks of dozens of instructions
// that the engine traces, compiles, links and re-enters across loop laps,
// slice boundaries and exceptions taken in the middle of generated code.
//
// Each seed builds one program in a flat 16 MB bus with no Macintosh object:
//
//   head:  SUBQ.L #1,counter ; BEQ done
//          MOVEA.L #ptr,A0..A6 ; MOVEA.L #stack,A7
//          <N random instructions>
//          BRA head
//   done:  BRA done
//
// and every exception vector points at `JMP head`, so a trap costs one lap
// instead of the run. The body is drawn from opcode templates (ALU, shifts,
// bit and bit-field operations, MOVEM, multiply/divide, BCD, Bcc/DBcc/Scc,
// ...) over register and memory operands, plus a share of raw random words
// that reach whatever the decoder holds. The interpreter is the reference
// (CLAUDE.md, "The interpreter is the accuracy oracle"); both cores run to
// the same random slice targets and must agree on every register, the
// clock and the whole bus after each slice.
//
//   jit_program_fuzz [--model 0|20|30|40] [--seeds N] [--first S] [--extra S,S..]
//                    [--len N] [--raw PERMILLE] [--slices N] [--budget CYCLES]
//                    [-v] [--trace] [--shrink] [--bisect] [--watch-jit]
//                    [--patch ADDR=WORD] [--progress] [--smc] [--irq] [--irq-timed] [--fpu] [--ext] [--ext2] [--lc040] [--sys] [--fpexc] [--savestate] [--dcache] [--mmu] [--mmuprot] [--mmutt] [--mmupage] [--tcflip] [--vmrte] [--devport] [--splitpage] [--overlay] [--overlaynow] [--pagecross] [--atcset] [--debt] [--fullext] [--aline] [--ticks] [--icache]
//
// A failure prints the seed; `--first S --seeds 1 -v` replays it alone.
// `--shrink` turns body instructions into NOPs while a divergence remains,
// `--bisect` finds the smallest single-slice clock target that still
// diverges, `--trace` adds the interpreter's instruction trace and its
// stores into the program, and POM68K_JIT_DISPATCH_RING=1 the engine's last
// dispatches. A host fault in generated code prints lr, the code before it
// and the ring (onCrash).

#include "MoiraCompat.h"
#include "JitTestConfig.h"
#include "SaveState.h"
#include "jit/JitEngine.h"

#include <algorithm>
#include <bit>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#if defined(__APPLE__) && defined(__aarch64__)
#include <sys/ucontext.h>
#endif
// GuestRam's page write tracking: the hosts whose fault delivery it was
// proven on
#if defined(__linux__) || defined(__APPLE__)
#define FUZZ_TRACK_WRITES 1
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#else
#define FUZZ_TRACK_WRITES 0
#endif

namespace {

// SIGSEGV inside generated code: name the host site and the guest state.
jit::Engine* gEngine = nullptr;
moira::Moira* gNat = nullptr;
#if !defined(_WIN32)   // POSIX signals: a diagnostic, absent from the MSVC build
void onCrash(int sig, siginfo_t* info, void* uc) {
    std::fprintf(stderr, "\n[jit_program_fuzz] signal %d at %p\n", sig,
                 sig == SIGTERM ? nullptr : info->si_addr);
#if defined(__APPLE__) && defined(__aarch64__)
    const auto* ss = &static_cast<ucontext_t*>(uc)->uc_mcontext->__ss;
    std::fprintf(stderr, "  pc=%llx lr=%llx x14=%llx x15=%llx x16=%llx\n",
                 (unsigned long long)ss->__pc, (unsigned long long)ss->__lr,
                 (unsigned long long)ss->__x[14], (unsigned long long)ss->__x[15],
                 (unsigned long long)ss->__x[16]);
    const uint32_t* lr = reinterpret_cast<const uint32_t*>(ss->__lr);
    std::fprintf(stderr, "  code before lr:");
    for (int i = -48; i < 4; i++) std::fprintf(stderr, "%s%08x", (i + 48) % 8 ? " " : "\n    ", lr[i]);
    std::fprintf(stderr, "\n");
#else
    (void)uc;
#endif
    if (gNat) std::fprintf(stderr, "  guest pc=%08X clock=%lld\n", gNat->getPC(), (long long)gNat->getClock());
    if (gEngine) {
        unsigned count = 0, head = 0;
        const auto* ev = gEngine->dispatchRing(count, head);
        for (unsigned k = count < 12 ? count : 12; k > 0; k--) {
            const auto& e = ev[(head + jit::Engine::kDispatchRing - k) % jit::Engine::kDispatchRing];
            std::fprintf(stderr, "  ring pc=%08X clock=%lld kind=%u exit=%u instrs=%u\n",
                         e.pc, (long long)e.clock, e.kind, e.exit, e.instrs);
        }
    }
    std::_Exit(128 + sig);
}
#endif

#if FUZZ_TRACK_WRITES
void onSegv(int sig, siginfo_t* info, void* uc);
#endif

// One core's guest RAM, and which of its host pages were written.
//
// Both cores' 16 MB images used to be compared whole after every slice and
// zeroed whole for every program: 32 MB read per slice, so the sets were
// bound by memory bandwidth (six in parallel ran two to seven times their
// time alone). After a slice that started from equal images, a differing
// byte can only be in a page one side wrote during it. The bus callbacks do
// not see every such write: the translated side also stores through the
// host pointers dataSpan() hands out (direct040's and native040's stores,
// MOVE16, MOVEM), whose spans run to the end of RAM and outlive the call in
// the engine's memos and TLBs. The MMU does see them: the image is mapped
// read-only, the first store to a page — from any instruction, generated
// code included — faults, and the handler records the page and opens it
// for writing. A compare that finds the written pages equal closes them
// again, so the next slice records afresh. `written` is since that last
// compare; `dirty` since the last zeroing (load() zeroes those only).
// [B] POSIX mprotect(): an access the protection forbids raises SIGSEGV.
// Linux delivers it with si_addr the faulting byte, and a handler that
// returns restarts the faulting instruction (the store then completes).
// macOS does the same but raises SIGBUS for a mapped page's protection
// (SIGSEGV is an unmapped address there; measured on Darwin 27.2, arm64,
// 16 KB pages, 2026-12-24): both signals are handled.
// Elsewhere (and with FUZZ_FULL_COMPARE=1, or when start()'s self-test
// fails) the image is plain memory and the harness compares and zeroes it
// whole, as before. Every judged program also ends with one whole compare:
// a write the record missed fails the run instead of passing.
class GuestRam {
public:
    // Decides once, before any image exists, whether images are tracked
    static void start() {
#if FUZZ_TRACK_WRITES
        const char* full = std::getenv("FUZZ_FULL_COMPARE");
        if (full && std::strcmp(full, "0") != 0) return;
        page_ = size_t(sysconf(_SC_PAGESIZE));
        if (page_ < 256 || (page_ & (page_ - 1)) != 0) return;
        struct sigaction sa {};
        sa.sa_sigaction = onSegv;
        sa.sa_flags = SA_SIGINFO;
        if (sigaction(SIGSEGV, &sa, nullptr) != 0 || sigaction(SIGBUS, &sa, nullptr) != 0) return;
        tracking_ = true;
        // Pages 1 and 3 of four stored to, 3 through a volatile pointer:
        // exactly those two recorded, both stores in place.
        GuestRam t(4 * page_);
        t[page_ + 7] = 2;
        *static_cast<volatile uint8_t*>(t.data() + 4 * page_ - 1) = 3;
        tracking_ = t.written_[0] == 0xA && t.dirty_[0] == 0xA && t[page_ + 7] == 2 && t[4 * page_ - 1] == 3;
#endif
        if (!tracking_)
            std::fprintf(stderr, "[jit_program_fuzz] page write tracking unavailable: whole-RAM compare\n");
    }
    static bool tracking() { return tracking_; }
    static size_t page() { return page_; }
    // A store to a read-only page of an image: recorded and opened, true;
    // else false (a fault of the program's own). Async-signal-safe.
    static bool resolve(const void* addr) {
#if FUZZ_TRACK_WRITES
        const auto* a = static_cast<const uint8_t*>(addr);
        for (GuestRam* r : slots_) {
            if (!r || a < r->data_ || a >= r->data_ + r->size_) continue;
            const size_t u = size_t(a - r->data_) / page_;
            const uint64_t bit = 1ull << (u & 63);
            if (r->written_[u >> 6] & bit) return false;   // already open: not ours
            if (mprotect(r->data_ + u * page_, page_, PROT_READ | PROT_WRITE) != 0) return false;
            r->written_[u >> 6] |= bit;
            r->dirty_[u >> 6] |= bit;
            return true;
        }
#else
        (void)addr;
#endif
        return false;
    }

    GuestRam() = default;
    explicit GuestRam(size_t n) : size_(n) {
        if (n == 0) return;
#if FUZZ_TRACK_WRITES
        if (tracking_) {
            void* m = mmap(nullptr, n, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (m == MAP_FAILED) { std::perror("mmap"); std::abort(); }
            data_ = static_cast<uint8_t*>(m);
            written_.assign(((n + page_ - 1) / page_ + 63) / 64, 0);
            dirty_ = written_;
            for (GuestRam*& s : slots_) if (!s) { s = this; return; }
            std::fprintf(stderr, "[jit_program_fuzz] too many tracked images\n");
            std::abort();
        }
#endif
        data_ = static_cast<uint8_t*>(std::calloc(n, 1));
        if (!data_) { std::perror("calloc"); std::abort(); }
    }
    GuestRam(const GuestRam&) = delete;
    GuestRam& operator=(const GuestRam&) = delete;
    GuestRam(GuestRam&& o) noexcept { take(o); }
    GuestRam& operator=(GuestRam&& o) noexcept {
        if (this != &o) { release(); take(o); }
        return *this;
    }
    ~GuestRam() { release(); }

    uint8_t* data() { return data_; }
    const uint8_t* data() const { return data_; }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    uint8_t& operator[](size_t i) { return data_[i]; }
    const uint8_t& operator[](size_t i) const { return data_[i]; }
    uint8_t* begin() { return data_; }
    uint8_t* end() { return data_ + size_; }
    const uint8_t* begin() const { return data_; }
    const uint8_t* end() const { return data_ + size_; }

    bool tracked() const { return !written_.empty(); }
    const std::vector<uint64_t>& written() const { return written_; }
    // The written pages closed again: what the next slice writes is recorded
    void closeWritten() {
        runs(written_, [&](size_t u, size_t n) { protect(u, n, false); });
        std::fill(written_.begin(), written_.end(), 0);
    }
    // The pages written since the last zeroing zeroed, and closed
    void zeroDirty() {
        runs(dirty_, [&](size_t u, size_t n) {
            protect(u, n, true);
            std::memset(data_ + u * page_, 0, std::min(n * page_, size_ - u * page_));
            protect(u, n, false);
        });
        std::fill(written_.begin(), written_.end(), 0);   // written is inside dirty
        std::fill(dirty_.begin(), dirty_.end(), 0);
    }

private:
    // Each run of consecutive set bits: its first page and its length
    template <class F> static void runs(const std::vector<uint64_t>& bits, F f) {
        const size_t total = bits.size() * 64;
        for (size_t u = 0; u < total;) {
            if (!(bits[u >> 6] >> (u & 63) & 1)) { u++; continue; }
            size_t e = u + 1;
            while (e < total && (bits[e >> 6] >> (e & 63) & 1)) e++;
            f(u, e - u);
            u = e;
        }
    }
    void protect(size_t u, size_t n, bool writable) {
#if FUZZ_TRACK_WRITES
        const int prot = writable ? PROT_READ | PROT_WRITE : PROT_READ;
        if (mprotect(data_ + u * page_, std::min(n * page_, size_ - u * page_), prot) != 0) {
            std::perror("mprotect");
            std::abort();
        }
#else
        (void)u; (void)n; (void)writable;
#endif
    }
    void take(GuestRam& o) {
        data_ = o.data_; size_ = o.size_;
        written_ = std::move(o.written_); dirty_ = std::move(o.dirty_);
        for (GuestRam*& s : slots_) if (s == &o) s = this;
        o.data_ = nullptr; o.size_ = 0;
        o.written_.clear(); o.dirty_.clear();
    }
    void release() {
        for (GuestRam*& s : slots_) if (s == this) s = nullptr;
#if FUZZ_TRACK_WRITES
        if (tracked()) { if (data_) munmap(data_, size_); }
        else
#endif
        std::free(data_);
        data_ = nullptr; size_ = 0;
        written_.clear(); dirty_.clear();
    }
    uint8_t* data_ = nullptr;
    size_t size_ = 0;
    std::vector<uint64_t> written_, dirty_;
    static inline bool tracking_ = false;
    static inline size_t page_ = 4096;
    static inline GuestRam* slots_[8] = {};
};

#if FUZZ_TRACK_WRITES
// A store to a tracked image's closed page is recorded and resumed; any
// other fault is a crash.
void onSegv(int sig, siginfo_t* info, void* uc) {
    if ((sig == SIGSEGV || sig == SIGBUS) && GuestRam::resolve(info->si_addr)) return;
    onCrash(sig, info, uc);
}
#endif

// --devport: a 4 KB "device" page inside the data area. Every byte read
// there returns a running counter and advances it, so a read performed one
// time too many or too few on either side — an access the RTE $B
// continuation must not re-issue, a replayed thunk — shows in the
// registers and in `portReads`. The direct views refuse the page, so the
// translator reaches it through the bus as a board's I/O would be.
bool gDevPort = false;
constexpr uint32_t kPort = 0x00018000;
// --splitpage: the same counter answers in a window in the middle of a RAM
// page, [kSplitDev, kSplitDevEnd); the rest of the page is RAM. dataSpan()
// gives the page in two spans, one ending inside it and one starting inside
// it, as a board whose I/O window does not fill a 4 KB page.
// CpuSeam::pomDirectProbe()'s table of 4 KB pages may take only a page its
// span memo holds whole: an entry filled from either span would serve the
// window's bytes from host memory, and its reads would go missing on the
// translated side.
bool gSplitPage = false;

// --codebytes N: the backend's code buffer is N bytes (Backend::setCodeBytes;
// native040's own is 32 MiB, which no set fills), so that compilation finds
// it full and drops it; the set fails unless it did (on x86-64, unless the
// runs' shared code was placed again after a drop)
size_t gCodeBytes = 0;
constexpr uint32_t kSplitPage = 0x00019000, kSplitDev = 0x00019800, kSplitDevEnd = 0x00019C00;

// --overlay: an overlay over one page of the data area, the boards'
// overlay_ (Q605Memory, CentrisMemory, Q700Memory, Q630Memory, MscMemory)
// with the code left running beside it. While it is up the page reads ROM
// bytes and drops stores, and dataSpan() refuses it; while it is down
// dataSpan() serves it as RAM and the switch page as ROM, for reads. A read
// of the switch page under the overlay latches its removal, applied at the
// next slice boundary; the overlay goes back up at random slice boundaries
// (the warm restart's re-arm, Q605Memory::consumeRestart). Each move makes
// the boards' own announcement (FuzzCpu::mapChanged). The interpreter sees
// the overlay on every bus access; a cache of a dataSpan() answer that
// outlives a move reads or writes the RAM behind the ROM.
// On the boards themselves codeSpan() refuses everything while the overlay
// is up, so no direct instruction runs under it; here the program keeps
// running directly and meets every answer dataSpan() has given before.
// --overlaynow: the moves happen inside the access that causes them, as on
// the boards (read8 of the ROM window, MscMemory's PMU onWake from a device
// tick): a read of the switch page under the overlay takes it down at once,
// and a read or a store at kRaise (a device page) puts it back up at once.
// Each announcement closes the fetch window in the middle of the
// instruction that made the access, and moves the map generation under
// any span that instruction proved before it.
bool gOverlay = false;
bool gOverlayNow = false;
constexpr uint32_t kOverlay = 0x00014000;
constexpr uint32_t kSwitch = 0x00016000;
constexpr uint32_t kRaise = 0x00017000;
// --pagecross (68040, implies --mmu): the program straddles the end of a
// logical page, and the next logical page is mapped to another physical
// page (kCrossPhys, its descriptor swapped with that page's). The physical
// neighbours of the two code pages hold the complement of what their
// logical neighbours hold, so a fetch window read past either end of its
// page reads wrong words. The code base is seeded: a MOVEA.L #imm,An of the
// prologue (three words) at $FF8 or $FFA of the page, whose first word
// after the opcode is inside the page and whose prefetch is not; the head
// at $FFE, so that JMP head.L from the next page lands one word below the
// window; or the page end at a seeded place in the body.
// CpuSeam::pomDirectCoversSpan's two range terms refuse those words.
bool gPageCross = false;
constexpr uint32_t kCrossPhys = 0x00060000;
// --atcset (68040, implies --mmu, 4 KB pages): A0..A6 start on seven pages
// 64 KB apart, all in set 0 of the data ATC (four ways), so that a data
// access misses and evicts all the time, and an instruction's second
// access can find its page gone after its first one inserted another.
// direct040's runMoveMM proved its destination before a source access
// through Moira: without asking again it stores through an evicted entry.
bool gAtcSet = false;
constexpr uint32_t kAtcSetBase = 0x00100000;

const uint8_t* overlayRom() {
    static const auto rom = [] {
        std::vector<uint8_t> r(0x1000);
        for (uint32_t i = 0; i < r.size(); i++) r[i] = uint8_t(i * 0x3B + 0xC5);
        return r;
    }();
    return rom.data();
}

class FuzzCpu : public MoiraCompat {
public:
    // withRam false: a core whose image the caller moves in (--savestate)
    explicit FuzzCpu(bool withRam = true) : mem(withRam ? size_t(1) << 24 : 0) {}
    GuestRam mem;
    mutable uint64_t portReads = 0;   // --devport
    // --overlay: the overlay's state and its moves (both directions)
    bool overlayUp = false;
    bool overlayLatch = false;           // the switch page was read under the overlay
    uint64_t overlayDowns = 0;           // removals applied, every program
    uint64_t overlayNowMoves = 0;        // --overlaynow: moves made inside an access
    mutable uint64_t overlaySpans = 0;   // dataSpan() answers that served kOverlay's page as RAM
    // What a board's jitMapChanged() does when the overlay moves: the write
    // guard's map flag, the CPU's map generation and data TLB, the 68040
    // fetch window.
    void mapChanged() {
        if (guard) guard->invalidate();
        pomJitMapMoved();
        closeFetchWindow();
    }
    void raiseOverlay() { overlayUp = true; overlayLatch = false; mapChanged(); }
    void lowerOverlay() { overlayUp = overlayLatch = false; overlayDowns++; mapChanged(); }
    static bool inOverlay(moira::u32 a) { return gOverlay && (a & 0xFFF000) == kOverlay; }
    static bool inSwitch(moira::u32 a) { return gOverlay && (a & 0xFFF000) == kSwitch; }
    static bool inRaise(moira::u32 a) { return gOverlayNow && (a & 0xFFF000) == kRaise; }
    // --overlaynow: the overlay goes up at once (a read or store at kRaise)
    void raiseNow() { if (!overlayUp) { overlayNowMoves++; raiseOverlay(); } }
    // Where the plain RAM that holds `p` ends: the next page that is not
    // RAM (the device port, the switch page, the overlay while it is up).
    // `code`: for fetches, which never take the two overlay pages.
    uint32_t ramEnd(uint32_t p, bool code) const {
        uint32_t end = uint32_t(mem.size());
        if (gDevPort && p < kPort) end = std::min(end, kPort);
        if (gSplitPage && p < kSplitDev) end = std::min(end, kSplitDev);
        if (gOverlay && p < kSwitch) end = std::min(end, kSwitch);
        if (gOverlayNow && p < kRaise) end = std::min(end, kRaise);
        if (gOverlay && p < kOverlay && (code || overlayUp)) end = std::min(end, kOverlay);
        return end;
    }
    jit::CodeGuard* guard = nullptr;
    // --trace: report interpreter stores into the program itself.
    uint32_t watchLo = 1, watchHi = 0;
    uint64_t interrupts = 0;          // --irq: levels actually taken

    // --irq-timed: a one-line "device" that raises IPL `evLevel` at the
    // absolute guest clock `assertAt` and drops it at `dropAt`. Both are
    // reached through sync(), i.e. in the middle of instructions and of
    // generated blocks, which is where a real board's VIA or SCSI chip
    // raises its line. `deadline` is what the engine's generated code
    // compares the clock with (Engine::setPeriphDeadline), as the
    // Cpu030/Cpu040 wrappers publish theirs.
    moira::i64 assertAt = INT64_MAX, dropAt = INT64_MAX, deadline = INT64_MAX;
    moira::u8 evLevel = 0;
    // --ticks: ... and one that asks for time again and again and changes
    // nothing, as most of a board's deadlines: a run goes on after it
    static inline bool ticks = false;
    moira::i64 tickAt = INT64_MAX;
    void arm(moira::i64 at, moira::i64 drop, moira::u8 level) {
        assertAt = at; dropAt = drop; evLevel = level;
        if (ticks) tickAt = clock + 40;
        deadline = std::min(at, tickAt);
    }
    void serviceEvents() {
        if (clock >= assertAt) {
            setIPL(evLevel);
            assertAt = INT64_MAX;
        }
        if (clock >= dropAt) {
            setIPL(0);
            dropAt = INT64_MAX;
        }
        if (clock >= tickAt) tickAt = clock + 20 + clock % 97;
        deadline = std::min({assertAt, dropAt, tickAt});
    }
    void setDebt(int accumulated, int stalled) {
        budget.accumulated = accumulated;
        budget.stalled = stalled;
    }
    void sync(int cycles) override {
        clock += cycles;
        if (clock >= deadline) serviceEvents();
    }

    uint64_t vectors[256] = {};       // willExecute, by vector
    uint64_t jumps[256] = {};         // --stats: exceptions taken (didJumpToVector)
    uint64_t fpuInstrs = 0;           // --stats: F-line opcodes executed

private:
public:
    const char* logTag = nullptr;     // FUZZ_LOG_SLICES: name printed with each exception
    // FUZZ_CACR_FLUSH=0 disables it: the board wrappers' contract
    // (Cpu040::didChangeCACR, CentrisCpu, Q630Cpu, Q700Cpu) drops every
    // translated block on a CACR write; the harness honours it unless told.
    void (*onCacr)(FuzzCpu&) = nullptr;
private:
    void didChangeCACR(moira::u32) override { if (onCacr) onCacr(*this); }
    // Queue patch 19's delegate: the translated side reads its 68040
    // instruction words from `mem` (the reference keeps the window off, so
    // every 68040 slice also compares a windowed fetch with a bus fetch).
    // The device page and the mirrors above 16 MB stay on the bus.
public:
    mutable uint64_t fetchSpans = 0;
    mutable uint64_t crossSpans = 0;   // --pagecross: windows opened on kCrossPhys
private:
    const moira::u8* fetchSpan(moira::u32 phys, moira::u32& len) const override {
        len = 0;
        if (phys >= (1u << 24) || inPort(phys) || inOverlay(phys) || inSwitch(phys) || inRaise(phys)) return nullptr;
        len = ramEnd(phys, true) - phys;
        ++fetchSpans;
        if (gPageCross && (phys & ~0xFFFu) == kCrossPhys) ++crossSpans;
        return mem.data() + phys;
    }
    void willInterrupt(moira::u8 level) override {
        interrupts++;
        if (logTag) std::printf("    %s irq level %u pc=%08X clock=%lld sr=%04X sp=%08X vbr=%08X\n",
                                logTag, level, getPC0(), (long long)getClock(), getSR(),
                                getSP(), getVBR());
    }
    // Every exception path ends here, the FPU's own (execFpuException,
    // which has no willExecute) included: --stats counts from this hook.
    void didJumpToVector(int nr, moira::u32) override { jumps[nr & 0xFF]++; }
    void willExecute(moira::M68kException, moira::u16 vector) override {
        vectors[vector & 0xFF]++;
        if (logTag) std::printf("    %s exception vector %u pc=%08X clock=%lld sr=%04X tc040=%04X urp=%08X\n",
                                logTag, vector, getPC0(), (long long)getClock(), getSR(),
                                getTC040(), getURP040());
    }
public:
    static bool inPort(moira::u32 a) {
        return (gDevPort && (a & 0xFFF000) == kPort) ||
               (gSplitPage && (a & 0xFFFFFF) >= kSplitDev && (a & 0xFFFFFF) < kSplitDevEnd);
    }
    // --splitpage's proof: the window read (interpreter), the page's RAM
    // given to the translated side (a span that ends or starts inside it)
    mutable uint64_t splitReads = 0, splitSpans = 0;
private:
    moira::u8 read8(moira::u32 a) const override {
        if (inPort(a)) {
            if (gSplitPage && (a & 0xFFF000) == kSplitPage) splitReads++;
            return moira::u8(portReads++ * 0x9D + 0x31);
        }
        auto& self = *const_cast<FuzzCpu*>(this);
        if (inSwitch(a)) {
            if (overlayUp && gOverlayNow) { self.overlayNowMoves++; self.lowerOverlay(); }
            else if (overlayUp) self.overlayLatch = true;
            return overlayRom()[a & 0xFFF];
        }
        if (inRaise(a)) { self.raiseNow(); return overlayRom()[(a + 0x800) & 0xFFF]; }
        if (overlayUp && inOverlay(a)) return overlayRom()[a & 0xFFF];
        return mem[a & 0xFFFFFF];
    }
    moira::u16 read16(moira::u32 a) const override {
        if (inPort(a) || inSwitch(a) || inOverlay(a) || inRaise(a)) {
            const moira::u8 hi = read8(a);
            return moira::u16(hi << 8 | read8(a + 1));
        }
        return moira::u16((mem[a & 0xFFFFFF] << 8) | mem[(a + 1) & 0xFFFFFF]);
    }
    void write8(moira::u32 a, moira::u8 v) const override {
        auto& self = *const_cast<FuzzCpu*>(this);
        if (inRaise(a)) { self.raiseNow(); return; }
        if (inSwitch(a) || (overlayUp && inOverlay(a))) return;   // ROM: the store is dropped
        if (self.guard) self.guard->note(a & 0xFFFFFF, 1);
        if ((a & 0xFFFFFF) >= watchLo && (a & 0xFFFFFF) < watchHi)
            std::printf("    %s store $%06X <- $%02X by PC=%08X clock=%lld\n",
                        self.logTag ? self.logTag : "", a & 0xFFFFFF, v,
                        self.getPC0(), (long long)self.getClock());
        self.mem[a & 0xFFFFFF] = v;
    }
    void write16(moira::u32 a, moira::u16 v) const override {
        write8(a, moira::u8(v >> 8));
        write8(a + 1, moira::u8(v));
    }
};

// FUZZ_AUDIT_WRITES=1: the record held against the bytes themselves. Each
// image is copied whenever its pages close; at the next compare every page
// whose bytes changed since must be recorded as written, or the run stops.
// The whole-image copies make it slower than the compare it audits: a proof
// of the record (the generated code's stores included), not a mode to run.
struct WriteAudit {
    bool on = false;
    std::vector<uint8_t> copy[2];
    uint64_t changed = 0;   // page changes seen, every one recorded
};
WriteAudit gAudit;

// Both images' written pages closed (they are equal there), so the next
// slice's stores are recorded afresh
void closeImages(FuzzCpu& a, FuzzCpu& b) {
    a.mem.closeWritten();
    b.mem.closeWritten();
    if (gAudit.on) {
        gAudit.copy[0].assign(a.mem.begin(), a.mem.end());
        gAudit.copy[1].assign(b.mem.begin(), b.mem.end());
    }
}

void auditWrites(const FuzzCpu& a, const FuzzCpu& b) {
    const size_t pg = GuestRam::page();
    const FuzzCpu* img[2] = {&a, &b};
    for (int k = 0; k < 2; k++)
        for (size_t off = 0; off < img[k]->mem.size(); off += pg) {
            const size_t u = off / pg, n = std::min(pg, img[k]->mem.size() - off);
            if (std::memcmp(img[k]->mem.data() + off, gAudit.copy[k].data() + off, n) == 0) continue;
            gAudit.changed++;
            if (img[k]->mem.written()[u >> 6] >> (u & 63) & 1) continue;
            std::printf("[jit_program_fuzz] FAIL: audit: page $%06zX of the %s image changed, unrecorded\n",
                        off, k ? "translated side's" : "interpreter's");
            std::exit(1);
        }
}

// The two images equal, else false with `at` their lowest differing byte.
// `whole`: every byte; otherwise the pages either core wrote since the
// last compare that found them equal, in ascending order — the bytes that
// can differ — so `at` is the same lowest byte. Equal, those pages close.
bool sameRam(FuzzCpu& a, FuzzCpu& b, size_t& at, bool whole) {
    const auto first = [&](size_t from) {
        at = from;
        while (a.mem[at] == b.mem[at]) at++;
        return false;
    };
    if (whole || !a.mem.tracked() || !b.mem.tracked())
        return std::memcmp(a.mem.data(), b.mem.data(), a.mem.size()) == 0 || first(0);
    if (gAudit.on) auditWrites(a, b);
    const size_t pg = GuestRam::page();
    const auto& wa = a.mem.written();
    const auto& wb = b.mem.written();
    for (size_t w = 0; w < wa.size(); w++)
        for (uint64_t bits = wa[w] | wb[w]; bits; bits &= bits - 1) {
            const size_t off = (w * 64 + size_t(std::countr_zero(bits))) * pg;
            if (std::memcmp(a.mem.data() + off, b.mem.data() + off, std::min(pg, a.mem.size() - off)) != 0)
                return first(off);
        }
    closeImages(a, b);
    return true;
}

jit::MemoryHooks hooks(FuzzCpu* cpu) {
    jit::MemoryHooks h;
    h.self = cpu;
    // The bus mirrors its 16 MB every 16 MB (read8/write8 mask), but the
    // direct views do NOT: a mirrored view would let a store at $FF040044
    // reach the bytes of code at $040044 through a DTLB entry whose code
    // mask describes page $FF040, and the engine only learns of such an
    // alias through MemoryHooks::aliasCodeMask. Above 16 MB every access
    // therefore goes through the map, where the write guard sees it.
    h.codeSpan = [](void* s, uint32_t p, uint32_t& len) -> const uint8_t* {
        auto& c = *static_cast<FuzzCpu*>(s);
        // The port is I/O for fetches too: a board's codeSpan refuses its
        // register pages, and a jump into one (PEA/RTS onto $18xxx) must
        // reach the bus on both sides.
        if (p >= c.mem.size() || FuzzCpu::inPort(p) || FuzzCpu::inOverlay(p) || FuzzCpu::inSwitch(p) ||
            FuzzCpu::inRaise(p)) {
            len = 0;
            return nullptr;
        }
        len = c.ramEnd(p, true) - p;   // stop before the port and the overlay's pages
        return c.mem.data() + p;
    };
    h.dataSpan = [](void* s, uint32_t p, uint32_t& len, int write) -> uint8_t* {
        auto& c = *static_cast<FuzzCpu*>(s);
        len = 0;
        if (p >= c.mem.size() || FuzzCpu::inPort(p) || FuzzCpu::inRaise(p)) return nullptr;
        // --overlay: the switch page is ROM, readable once the overlay is
        // down (Q605Memory::dataSpan's ROM window); the covered page is RAM
        // only then.
        if (FuzzCpu::inSwitch(p)) {
            if (write || c.overlayUp) return nullptr;
            len = 0x1000 - (p & 0xFFF);
            return const_cast<uint8_t*>(overlayRom()) + (p & 0xFFF);
        }
        if (FuzzCpu::inOverlay(p)) {
            if (c.overlayUp) return nullptr;
            c.overlaySpans++;
        }
        len = c.ramEnd(p, false) - p;   // stop before the port and the overlay's pages
        if (gSplitPage && (p & ~0xFFFu) == kSplitPage) c.splitSpans++;
        return c.mem.data() + p;
    };
    h.setGuard = [](void* s, jit::CodeGuard* g) { static_cast<FuzzCpu*>(s)->guard = g; };
    h.ramBytes = [](void* s) { return uint32_t(static_cast<FuzzCpu*>(s)->mem.size()); };
    return h;
}

// splitmix64: a stable stream per seed on every host and compiler.
struct Rng {
    uint64_t s;
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint32_t below(uint32_t n) { return uint32_t(next() % n); }
    uint16_t w() { return uint16_t(next()); }
    bool chance(uint32_t permille) { return below(1000) < permille; }
};

constexpr uint32_t kHandler = 0x00001000;  // JMP head.L
constexpr uint32_t kCounter = 0x00001100;  // lap counter (long), then IRQ count
constexpr uint32_t kIrqHandler = 0x00001200;
constexpr uint32_t kBerrHandler = 0x00001280;  // --vmrte: repair, then RTE
constexpr uint32_t kTraceHandler = 0x00001300; // --tracebit: count, then RTE
constexpr uint32_t kJsrPtr  = 0x00001400;  // --fullext --ext: a memory-indirect JSR's pointer
constexpr uint32_t kStack   = 0x00030000;
constexpr uint32_t kData    = 0x00010000;  // A0..A6 start in [kData, kData+64K)
constexpr uint32_t kCode    = 0x00040000;
constexpr uint32_t kBodyWord = 29;         // first body word: after the prologue
bool gFpu = false;   // --fpu: 68040 with its FPU, 68030 with a 68882
bool gExt = false;   // --ext: the wider template set (Gen::ext); changes every program
bool gExt2 = false;  // --ext2: CAS2, MOVES, TAS, CINV/CPUSH, PFLUSH/PTEST (Gen::ext2)
bool gLc040 = false; // --lc040: with --model 40 --fpu, FPU code on a 68LC040 (F-line, format $4)
bool gFpExc = false;    // --fpexc: FPCR also arms FP exceptions (with --fpu)
bool gFpMem = false;    // --fpmem: ... and what it moves to and from memory (Gen::fpuMemory)
bool gSys = false;      // --sys: SR/USP/RTE/STOP system transitions (Gen::sys)
bool gDcache = false;   // --dcache: the architectural 68040 caches (POM68K_040_DCACHE), both on
bool gMmu = false;      // --mmu: identity translation through real tables (68030/68040)
bool gMmuProt = false;  // --mmuprot: with --mmu, random data pages write-protected / supervisor-only
bool gMmuTt = false;    // --mmutt: with --mmu, random transparent-translation registers
bool gMmuPage = false;  // --mmupage: with --mmu, a seeded page size (030 256 B-32 KB, 040 4/8 KB)
// --debt: the cycle budget is set at a program's start and at slice
// boundaries, identically on both cores, to a debt (budget.accumulated in
// [-454, 1], Moira's syncCyclePenalty() bound) and a stalled count, so that
// the instructions after it take the stalled branch of the charge: a 68040
// charge is never below 2 (no cache discount on Dirk's core), so nothing
// else reaches native040's chargeSlow() (TODO, S5)
bool gDebt = false;
// --icache (68030): each program starts with a seeded CACR, most of them with
// the instruction cache on (load()). Without it a program runs with the cache
// off until a random MOVEC turns it on, and a backend whose runs need the
// cache enters almost none.
bool gIcache = false;
uint64_t gIcacheOn = 0;   // programs started with the cache on and not frozen
bool gALine = false;    // --aline: an A-line opcode where --ext has TRAP #n (the same programs else)
// --fullext: indexed operands also in the 68020's full format (base and
// index suppressed or not, base displacement null, word or long, memory
// indirect), the PC-relative form in LEA/PEA, full-format JSR in --ext's
// indexed call; draws randoms only when set
bool gFullExt = false;
bool gTcFlip = false;   // --tcflip: with --mmu (68040), TC's page size flips at slice boundaries, no PFLUSH
bool gVmRte = false;    // --vmrte: with --mmuprot, the bus-error handler repairs and RTEs
bool gTraceBit = false; // --tracebit: SR.T1 or T0 set at slice boundaries; vector 9 counts and RTEs
bool gT0Only = false;   // --t0only: --tracebit raising T0 only (68020 and up)
int gModel = 40;

class Gen {
public:
    Gen(Rng& r, std::vector<uint16_t>& out) : r_(r), o_(out) {}

    // Dn, (An), (An)+, -(An), d16(An), d8(An,Xn) — An in A0..A6.
    // `alterable` excludes nothing extra here (all of these are), `withAn`
    // adds An direct, `withImm` adds #imm of `size` (0 b, 1 w, 2 l).
    uint16_t ea(bool memOnly, bool withAn, bool withImm, int size,
                std::vector<uint16_t>& ext) {
        for (;;) {
            const uint32_t k = r_.below(withImm ? 10 : 9);
            const uint16_t reg = uint16_t(r_.below(7));
            switch (k) {
            case 0: case 1:
                if (memOnly) continue;
                return uint16_t(r_.below(8));                 // Dn
            case 2:
                if (memOnly || !withAn) continue;
                return uint16_t(0x08 | reg);                  // An
            case 3: return uint16_t(0x10 | reg);              // (An)
            case 4: return uint16_t(0x18 | reg);              // (An)+
            case 5: return uint16_t(0x20 | reg);              // -(An)
            case 6:
                ext.push_back(uint16_t(int16_t(r_.below(0x400)) - 0x200));
                return uint16_t(0x28 | reg);                  // d16(An)
            case 7: case 8: {
                if (gFullExt && r_.chance(600)) { fullIndex(ext); return uint16_t(0x30 | reg); }
                // Brief format: D/A, Xn, W/L, scale (020+), disp8.
                const uint16_t xn = uint16_t(r_.below(16));
                ext.push_back(uint16_t(xn << 12 | (r_.below(2) << 11) |
                                       (r_.below(4) << 9) | (r_.w() & 0xFF)));
                return uint16_t(0x30 | reg);
            }
            default:                                          // #imm
                if (size == 2) { ext.push_back(r_.w()); ext.push_back(r_.w()); }
                else ext.push_back(size == 0 ? uint16_t(r_.w() & 0xFF) : r_.w());
                return 0x3C;
            }
        }
    }

    // --fullext: a full-format extension word and its displacements. Most
    // are the forms without memory indirection (I/IS 000), with a
    // suppressed base given a long displacement into the data area so the
    // operand lands in plain memory; the rest are memory indirect (pre- and
    // post-indexed, outer displacement null, word, long) or BD SIZE 00,
    // reserved.
    void fullIndex(std::vector<uint16_t>& ext) {
        const uint16_t xn = uint16_t(r_.below(16));
        uint16_t w = uint16_t(xn << 12 | r_.below(2) << 11 | r_.below(4) << 9 | 0x100);
        const bool bs = r_.chance(300), is = r_.chance(400);
        if (bs) w |= 0x80;
        if (is) w |= 0x40;
        const uint32_t form = r_.below(1000);
        unsigned bdSize, iis = 0;
        if (form < 150) { bdSize = 1 + r_.below(3); iis = is ? 1 + r_.below(3) : (r_.chance(500) ? 1 + r_.below(3) : 5 + r_.below(3)); }
        else if (form < 180) bdSize = 0;
        else bdSize = bs ? (r_.chance(800) ? 3 : 1 + r_.below(2)) : 1 + r_.below(3);
        w |= uint16_t(bdSize << 4 | iis);
        ext.push_back(w);
        const uint32_t bd = bs ? kData + r_.below(0x20000) : uint32_t(int32_t(r_.below(0x400)) - 0x200);
        if (bdSize == 2) ext.push_back(uint16_t(bd));
        if (bdSize == 3) { ext.push_back(uint16_t(bd >> 16)); ext.push_back(uint16_t(bd)); }
        if (iis & 3) {
            const uint32_t od = uint32_t(int32_t(r_.below(0x400)) - 0x200);
            if ((iis & 3) == 2) ext.push_back(uint16_t(od));
            if ((iis & 3) == 3) { ext.push_back(uint16_t(od >> 16)); ext.push_back(uint16_t(od)); }
        }
    }

    // Control addressing only: (An), d16(An), d8(An,Xn).
    uint16_t control(std::vector<uint16_t>& ext) {
        for (;;) {
            const uint16_t m = ea(true, false, false, 2, ext);
            if ((m & 0x38) == 0x18 || (m & 0x38) == 0x20) { ext.clear(); continue; }
            return m;
        }
    }

    void emit(uint16_t op, const std::vector<uint16_t>& a = {},
              const std::vector<uint16_t>& b = {}) {
        o_.push_back(op);
        o_.insert(o_.end(), a.begin(), a.end());
        o_.insert(o_.end(), b.begin(), b.end());
    }

    void one(uint32_t rawPermille) {
        if (r_.chance(rawPermille)) {
            const uint32_t n = 1 + r_.below(3);
            for (uint32_t i = 0; i < n; i++) o_.push_back(r_.w());
            return;
        }
        if (gFpu && r_.chance(200)) { fpu(); return; }
        if (gExt && r_.chance(250)) { ext(); return; }
        if (gSys && r_.chance(120)) { sys(); return; }
        if (gExt2 && r_.chance(150)) { ext2(); return; }
        std::vector<uint16_t> e1, e2;
        const uint16_t dn = uint16_t(r_.below(8));
        const uint16_t sz = uint16_t(r_.below(3));
        switch (r_.below(30)) {
        case 0: case 1: case 2: {   // MOVE / MOVEA
            static const uint16_t code[3] = {1, 3, 2};
            const uint16_t src = ea(false, sz != 0, true, sz, e1);
            uint16_t dst;
            if (sz != 0 && r_.chance(150)) dst = uint16_t(0x08 | r_.below(7));
            else dst = ea(false, false, false, sz, e2);
            const uint16_t dmode = (dst >> 3) & 7, dreg = dst & 7;
            emit(uint16_t(code[sz] << 12 | dreg << 9 | dmode << 6 | src), e1, e2);
            break;
        }
        case 3: case 4: case 5: {   // ADD/SUB/AND/OR/CMP <ea>,Dn | Dn,<ea>
            static const uint16_t base[5] = {0xD000, 0x9000, 0xC000, 0x8000, 0xB000};
            const uint32_t k = r_.below(5);
            const bool toEa = k < 4 && r_.chance(400);
            const bool an = (k < 2 || k == 4) && sz != 0;
            const uint16_t m = toEa ? ea(true, false, false, sz, e1)
                                    : ea(false, an, true, sz, e1);
            emit(uint16_t(base[k] | dn << 9 | (toEa ? 0x100 : 0) | sz << 6 | m), e1);
            break;
        }
        case 6: {                   // EOR Dn,<ea>
            emit(uint16_t(0xB100 | dn << 9 | sz << 6 | ea(false, false, false, sz, e1)), e1);
            break;
        }
        case 7: {                   // ADDA/SUBA/CMPA .W/.L
            static const uint16_t base[3] = {0xD0C0, 0x90C0, 0xB0C0};
            const uint16_t l = uint16_t(r_.below(2));
            const uint16_t m = ea(false, true, true, l ? 2 : 1, e1);
            emit(uint16_t(base[r_.below(3)] | r_.below(7) << 9 | l << 8 | m), e1);
            break;
        }
        case 8: case 9: {           // ORI/ANDI/SUBI/ADDI/EORI/CMPI
            static const uint16_t base[6] = {0x0000, 0x0200, 0x0400, 0x0600, 0x0A00, 0x0C00};
            if (sz == 2) { e1.push_back(r_.w()); e1.push_back(r_.w()); }
            else e1.push_back(sz == 0 ? uint16_t(r_.w() & 0xFF) : r_.w());
            const uint16_t m = ea(false, false, false, sz, e2);
            emit(uint16_t(base[r_.below(6)] | sz << 6 | m), e1, e2);
            break;
        }
        case 10: case 11: {         // ADDQ/SUBQ
            const bool an = sz != 0 && r_.chance(150);
            const uint16_t m = an ? uint16_t(0x08 | r_.below(7)) : ea(false, false, false, sz, e1);
            emit(uint16_t(0x5000 | r_.below(8) << 9 | r_.below(2) << 8 | sz << 6 | m), e1);
            break;
        }
        case 12: {                  // MOVEQ
            emit(uint16_t(0x7000 | dn << 9 | (r_.w() & 0xFF)));
            break;
        }
        case 13: case 14: {         // shifts/rotates, register and memory
            if (r_.chance(150)) {
                const uint16_t m = ea(true, false, false, 1, e1);
                emit(uint16_t(0xE0C0 | r_.below(4) << 9 | r_.below(2) << 8 | m), e1);
            } else {
                emit(uint16_t(0xE000 | r_.below(8) << 9 | r_.below(2) << 8 | sz << 6 |
                              r_.below(2) << 5 | r_.below(4) << 3 | r_.below(8)));
            }
            break;
        }
        case 15: {                  // CLR/NEG/NOT/NEGX/TST
            static const uint16_t base[5] = {0x4200, 0x4400, 0x4600, 0x4000, 0x4A00};
            const uint32_t k = r_.below(5);
            emit(uint16_t(base[k] | sz << 6 | ea(false, false, k == 4, sz, e1)), e1);
            break;
        }
        case 16: {                  // SWAP/EXT.W/EXT.L/EXTB.L
            static const uint16_t base[4] = {0x4840, 0x4880, 0x48C0, 0x49C0};
            emit(uint16_t(base[r_.below(4)] | dn));
            break;
        }
        case 17: {                  // LEA / PEA
            // --fullext: (bd,PC,Xn) too, in the full format
            const uint16_t m = gFullExt && r_.chance(300) ? (fullIndex(e1), uint16_t(0x3B)) : control(e1);
            if (r_.chance(800)) emit(uint16_t(0x41C0 | r_.below(7) << 9 | m), e1);
            else emit(uint16_t(0x4840 | m), e1);
            break;
        }
        case 18: {                  // MULU/MULS/DIVU/DIVS .W
            static const uint16_t base[4] = {0xC0C0, 0xC1C0, 0x80C0, 0x81C0};
            emit(uint16_t(base[r_.below(4)] | dn << 9 | ea(false, false, true, 1, e1)), e1);
            break;
        }
        case 19: {                  // MULx.L / DIVx.L (32 and 64 bit forms)
            const bool div = r_.chance(500);
            const uint16_t ext = uint16_t(r_.below(8) << 12 | r_.below(2) << 11 |
                                          r_.below(2) << 10 | r_.below(8));
            const uint16_t m = ea(false, false, true, 2, e2);
            emit(uint16_t((div ? 0x4C40 : 0x4C00) | m), {ext}, e2);
            break;
        }
        case 20: {                  // BTST/BCHG/BCLR/BSET, dynamic and static
            const uint16_t kind = uint16_t(r_.below(4) << 6);
            if (r_.chance(500)) {
                emit(uint16_t(0x0100 | dn << 9 | kind | ea(false, false, kind == 0, 0, e1)), e1);
            } else {
                e1.push_back(uint16_t(r_.below(64)));
                emit(uint16_t(0x0800 | kind | ea(false, false, false, 0, e2)), e1, e2);
            }
            break;
        }
        case 21: {                  // bit fields
            const uint16_t kind = uint16_t(r_.below(8));
            uint16_t m;
            if (r_.chance(500)) m = dn;
            else m = control(e2);
            const uint16_t ext = uint16_t(r_.below(8) << 12 | r_.below(2) << 11 |
                                          r_.below(32) << 6 | r_.below(2) << 5 | r_.below(32));
            emit(uint16_t(0xE8C0 | kind << 8 | m), {ext}, e2);
            break;
        }
        case 22: {                  // ADDX/SUBX/ABCD/SBCD, register and -(An)
            static const uint16_t base[4] = {0xD100, 0x9100, 0xC100, 0x8100};
            const uint32_t k = r_.below(4);
            const uint16_t s = k < 2 ? uint16_t(sz << 6) : 0;
            const uint16_t rm = r_.chance(300) ? 0x08 : 0;
            const uint16_t rx = rm ? uint16_t(r_.below(7)) : dn;
            const uint16_t ry = rm ? uint16_t(r_.below(7)) : uint16_t(r_.below(8));
            emit(uint16_t(base[k] | rx << 9 | s | rm | ry));
            break;
        }
        case 23: {                  // EXG / CMPM / CHK.W
            switch (r_.below(3)) {
            case 0: {
                static const uint16_t mode[3] = {0x40, 0x48, 0x88};
                emit(uint16_t(0xC100 | dn << 9 | mode[r_.below(3)] | r_.below(7)));
                break;
            }
            case 1:
                emit(uint16_t(0xB108 | r_.below(7) << 9 | sz << 6 | r_.below(7)));
                break;
            default:
                emit(uint16_t(0x4180 | dn << 9 | ea(false, false, true, 1, e1)), e1);
                break;
            }
            break;
        }
        case 24: {                  // MOVEM, both directions
            const uint16_t mask = uint16_t(r_.w() & 0x7FFF);  // never A7
            const uint16_t l = uint16_t(r_.below(2) << 6);
            if (r_.chance(500)) {
                uint16_t m = r_.chance(300) ? uint16_t(0x20 | r_.below(7)) : control(e2);
                emit(uint16_t(0x4880 | l | m), {mask}, e2);
            } else {
                uint16_t m = r_.chance(300) ? uint16_t(0x18 | r_.below(7)) : control(e2);
                emit(uint16_t(0x4C80 | l | m), {mask}, e2);
            }
            break;
        }
        case 25: {                  // Bcc.B / Bcc.W, short forward hops
            const uint16_t cc = uint16_t(r_.below(16));
            if (cc == 1) { emit(0x4E71); break; }             // no BSR: the stack is reset per lap
            if (r_.chance(500)) emit(uint16_t(0x6000 | cc << 8 | (2 + 2 * r_.below(8))));
            else emit(uint16_t(0x6000 | cc << 8), {uint16_t(4 + 2 * r_.below(8))});
            break;
        }
        case 26: {                  // DBcc, short backward or forward hop
            const int16_t disp = int16_t(r_.chance(300) ? -int(2 * r_.below(6)) : int(2 + 2 * r_.below(8)));
            emit(uint16_t(0x50C8 | r_.below(16) << 8 | dn), {uint16_t(disp)});
            break;
        }
        case 27: {                  // Scc / TAS
            if (r_.chance(800))
                emit(uint16_t(0x50C0 | r_.below(16) << 8 | ea(false, false, false, 0, e1)), e1);
            else
                emit(uint16_t(0x4AC0 | ea(false, false, false, 0, e1)), e1);
            break;
        }
        case 28: {                  // MOVE to/from CCR, MOVE from SR, ANDI/ORI/EORI to CCR
            switch (r_.below(4)) {
            case 0: emit(uint16_t(0x44C0 | ea(false, false, true, 1, e1)), e1); break;
            case 1: emit(uint16_t(0x42C0 | ea(false, false, false, 1, e1)), e1); break;
            case 2: emit(uint16_t(0x40C0 | ea(false, false, false, 1, e1)), e1); break;
            default: {
                static const uint16_t op[3] = {0x003C, 0x023C, 0x0A3C};
                emit(op[r_.below(3)], {uint16_t(r_.w() & 0xFF)});
                break;
            }
            }
            break;
        }
        default: {                  // LINK/UNLK pair or NOP
            if (r_.chance(500)) {
                const uint16_t an = uint16_t(r_.below(7));
                emit(uint16_t(0x4E50 | an), {uint16_t(-int(2 * r_.below(16)))});
                emit(uint16_t(0x4E58 | an));
            } else {
                emit(0x4E71);
            }
            break;
        }
        }
    }

    // FPU general instructions ($F200 + EA, command word). Arithmetic the
    // 68040 implements in silicon (MC68040UM § 9.5 lists the rest as
    // unimplemented and trapping — FSIN/FETOX... — drawn here too, rarely,
    // since the trap is itself a path to judge), register and memory
    // sources in every format but packed, FMOVE out to Dn/memory, FPCR
    // rounding and precision bits with every exception left disabled, and
    // FBcc/FScc on the result.
    // --fpmem: what the FPU moves by (An)+, -(An) and relative to the PC,
    // FMOVEM's lists and control registers, FMOVECR, every operation
    void fpuMemory() {
        std::vector<uint16_t> e;
        const uint16_t an = uint16_t(r_.below(7)), fp = uint16_t(r_.below(8));
        auto stepped = [&](bool store) {   // an operand, the two moving modes as likely as the others
            const uint32_t k = r_.below(store ? 3 : 4);
            if (k == 0) return uint16_t(0x18 | an);
            if (k == 1) return uint16_t(0x20 | an);
            if (k == 3) { e.push_back(uint16_t(r_.below(0x40) * 2)); return uint16_t(0x3A); }
            return control(e);
        };
        static const uint16_t fmt[6] = {0, 1, 2, 4, 5, 6};
        switch (r_.below(6)) {
        case 0: { const uint16_t m = stepped(false); emit(0xF200 | m, {uint16_t(0x4000 | fmt[r_.below(6)] << 10 | fp << 7 | r_.below(128))}, e); break; }
        case 1: { const uint16_t m = stepped(true); emit(0xF200 | m, {uint16_t(0x6000 | fmt[r_.below(6)] << 10 | fp << 7)}, e); break; }
        case 2: {                    // FMOVEM.X list
            const bool store = r_.chance(500);
            uint16_t m = stepped(true), mode = 2;
            if ((m & 0x38) == (store ? 0x18 : 0x20)) m = uint16_t(0x10 | an);
            if ((m & 0x38) == 0x20) mode = 0;
            emit(0xF200 | m, {uint16_t((store ? 0xE000 : 0xC000) | mode << 11 | (r_.w() & 0xFF))}, e);
            break;
        }
        case 3: {                    // FMOVEM.L FPCR/FPSR/FPIAR (stores; loads of the last two)
            const bool store = r_.chance(600);
            const uint16_t m = stepped(true), l = uint16_t(1 + r_.below(store ? 7 : 3));
            emit(0xF200 | m, {uint16_t((store ? 0xA000 : 0x8000) | l << 10)}, e);
            break;
        }
        case 4: emit(0xF200, {uint16_t(0x5C00 | fp << 7 | r_.below(64))}); break;                      // FMOVECR
        default: emit(0xF200, {uint16_t(r_.below(8) << 10 | fp << 7 | r_.below(128))}); break;         // any operation
        }
    }
    void fpu() {
        if (gFpMem && r_.chance(450)) { fpuMemory(); return; }
        static const uint8_t ops[] = {
            0x00, 0x01, 0x03, 0x04, 0x18, 0x1A, 0x20, 0x21, 0x22, 0x23, 0x24,
            0x25, 0x26, 0x27, 0x28, 0x38, 0x3A, 0x40, 0x41, 0x44, 0x45, 0x58,
            0x5A, 0x5C, 0x60, 0x62, 0x64, 0x66, 0x68, 0x6C,
            0x0E, 0x10, 0x14, 0x1E, 0x1D, 0x30};
        std::vector<uint16_t> e;
        const uint16_t src = uint16_t(r_.below(8)), dst = uint16_t(r_.below(8));
        const uint8_t op = ops[r_.below(sizeof ops)];
        switch (r_.below(8)) {
        case 0: case 1: case 2:      // FPm,FPn
            emit(0xF200, {uint16_t(src << 10 | dst << 7 | op)});
            break;
        case 3: case 4: {            // <ea>,FPn in L/S/X/W/D/B
            static const uint16_t fmt[6] = {0, 1, 2, 4, 5, 6};
            static const int bytes[6] = {4, 4, 12, 2, 8, 1};
            const int f = int(r_.below(6));
            uint16_t m;
            if (bytes[f] <= 4 && fmt[f] != 2 && r_.chance(400)) m = uint16_t(r_.below(8));   // Dn
            else if (r_.chance(300)) {                                  // #imm
                m = 0x3C;
                for (int k = 0; k < (bytes[f] + 1) / 2; k++) e.push_back(r_.w());
                if (bytes[f] == 1) e.back() &= 0xFF;
            } else m = control(e);
            emit(uint16_t(0xF200 | m), {uint16_t(0x4000 | fmt[f] << 10 | dst << 7 | op)}, e);
            break;
        }
        case 5: {                    // FMOVE FPn,<ea> (L/S/W/B to Dn, any to memory)
            static const uint16_t fmt[6] = {0, 1, 2, 4, 5, 6};
            const int f = int(r_.below(6));
            uint16_t m;
            if (fmt[f] != 2 && fmt[f] != 5 && r_.chance(500)) m = uint16_t(r_.below(8));
            else m = control(e);
            emit(uint16_t(0xF200 | m), {uint16_t(0x6000 | fmt[f] << 10 | src << 7)}, e);
            break;
        }
        case 6: {                    // FMOVE.L #mode,FPCR: rounding/precision only
            // --fpexc arms exception enables too (bits 15-8: BSUN SNAN
            // OPERR OVFL UNFL DZ INEX2 INEX1): posted 6888x exceptions,
            // 68040 pre-instruction/format-$3 frames, and their vectors
            // 48-54 inside generated blocks.
            uint16_t v = uint16_t(r_.below(16) << 4);
            if (gFpExc) v |= uint16_t(r_.w() & 0xFF00);
            emit(0xF23C, {0x9000, 0, v});
            break;
        }
        default:                     // FBcc.W short hop / FScc Dn
            if (r_.chance(500))
                emit(uint16_t(0xF280 | r_.below(32)), {uint16_t(4 + 2 * r_.below(6))});
            else
                emit(uint16_t(0xF240 | r_.below(8)), {uint16_t(r_.below(32))});
            break;
        }
    }

    // --ext: calls and returns that really pair up, traps, CMP2/CHK2, CAS,
    // PACK/UNPK, MOVEP, NBCD, MOVE16 (68040) and cache enables through
    // MOVEC CACR — each a block terminator, a multi-access instruction or a
    // state the translator must flush on.
    // --sys: the state changes the engine must hand back to the
    // interpreter — SR writes that drop to user mode, arm T1 tracing or
    // flip the master bit; USP moves; an RTE through a hand-built format-0
    // frame; STOP. Every exception still lands on `JMP head`, which runs in
    // supervisor mode with A7 reset.
    void sys() {
        static const uint16_t srs[] = {0x2000, 0x2700, 0x2300, 0x0000, 0x0700,
                                       0x8000, 0xA000, 0x3000, 0x2010, 0x001F};
        const uint16_t sr = srs[r_.below(sizeof srs / sizeof srs[0])];
        switch (r_.below(6)) {
        case 0: emit(0x46FC, {sr}); break;                                   // MOVE #,SR
        case 1: {                                                            // ANDI/ORI/EORI #,SR
            static const uint16_t op[3] = {0x027C, 0x007C, 0x0A7C};
            emit(op[r_.below(3)], {uint16_t(r_.w() & 0xA71F)});
            break;
        }
        case 2: {                                                            // MOVE An,USP / USP,An
            const uint16_t an = uint16_t(r_.below(7));
            emit(uint16_t((r_.chance(500) ? 0x4E60 : 0x4E68) | an));
            break;
        }
        case 3:                                                              // format-0 frame, RTE
            emit(0x3F3C, {0x0000});                                          // MOVE.W #0,-(A7)
            emit(0x487A, {0x0008});                                          // PEA (8,PC): after RTE
            emit(0x3F3C, {sr});                                              // MOVE.W #sr,-(A7)
            emit(0x4E73);                                                    // RTE
            break;
        case 4:                                                              // STOP (rare)
            if (r_.chance(200)) emit(0x4E72, {uint16_t(0x2000 | r_.below(8) << 8)});
            else emit(0x4E71);
            break;
        default:                                                             // MOVE SR,Dn / CCR
            emit(uint16_t(0x40C0 | r_.below(8)));
            break;
        }
    }

    void ext() {
        std::vector<uint16_t> e;
        const uint16_t dn = uint16_t(r_.below(8));
        switch (r_.below(11)) {
        case 0: {   // BSR.S|.W|.L sub / BRA.S over / sub: MOVEQ; RTS|RTD
            const bool rtd = r_.chance(300);
            const uint16_t ret = rtd ? 0x4E74 : 0x4E75;
            const uint16_t skip = rtd ? 6 : 4;
            switch (r_.below(3)) {
            case 0: emit(0x6102); break;                    // BSR.S +2
            case 1: emit(0x6100, {0x0004}); break;          // BSR.W +4
            default: emit(0x61FF, {0x0000, 0x0006}); break; // BSR.L +6
            }
            emit(uint16_t(0x6000 | skip));                  // BRA.S past sub
            emit(uint16_t(0x7000 | dn << 9 | (r_.w() & 0xFF)));
            if (rtd) emit(ret, {uint16_t(r_.below(3) * 2)});
            else emit(ret);
            break;
        }
        case 1: {   // JSR (d16,PC) sub / BRA.S over / sub: ADDQ; RTS — or a JMP over an ILLEGAL
            const unsigned jk = r_.below(6);
            const uint16_t an = uint16_t(r_.below(7));
            if (jk == 0) {
                emit(0x4EBA, {0x0004});                     // JSR (4,PC) -> +6
                emit(0x6004);                               // BRA.S +4
                emit(uint16_t(0x5080 | r_.below(8) << 9 | dn)); // ADDQ.L #q,Dn
                emit(0x4E75);
            } else if (jk == 1) {
                emit(0x4EFA, {0x0004});                     // JMP (4,PC) -> +6
                emit(0x4AFC);                               // ILLEGAL (jumped over)
            } else if (jk == 4) {
                // JSR through an index: Dk = 2, (d8,PC,Dk.W) -> the sub past the BRA.S
                const uint16_t dk = uint16_t(r_.below(8));
                emit(uint16_t(0x7002 | dk << 9));           // MOVEQ #2,Dk
                if (gFullExt && r_.chance(400)) {
                    // the full format, memory indirect: An saved and pointed
                    // at the sub. Through a pointer pushed at (A7): ([A7]),
                    // ([0.W,A7]), ([0.L,A7]), ([A7,Dk.L]) with Dk 0, and
                    // ([0.W,A7],0.W) (an outer displacement, Moira's), the
                    // pointer dropped after. Through a pointer stored at
                    // kJsrPtr, base suppressed (the ROM's A-trap calls):
                    // ([kJsrPtr.W]), ([kJsrPtr.L]), ([kJsrPtr-4.W,Dk.W*4])
                    // with Dk 1, ([Dk.W*4]) with Dk kJsrPtr/4. An restored.
                    const unsigned f = r_.below(9);
                    std::vector<uint16_t> jx, setup;
                    switch (f) {
                    case 0: jx = {0x0151}; break;
                    case 1: jx = {0x0161, 0x0000}; break;
                    case 2: jx = {0x0171, 0x0000, 0x0000}; break;
                    case 3: jx = {uint16_t(dk << 12 | 0x0911)}; setup = {uint16_t(0x7000 | dk << 9)}; break;
                    case 4: jx = {0x0162, 0x0000, 0x0000}; break;
                    case 5: jx = {0x01E1, uint16_t(kJsrPtr)}; break;
                    case 6: jx = {0x01F1, uint16_t(kJsrPtr >> 16), uint16_t(kJsrPtr)}; break;
                    case 7: jx = {uint16_t(dk << 12 | 0x05A1), uint16_t(kJsrPtr - 4)};
                            setup = {uint16_t(0x7001 | dk << 9)}; break;            // MOVEQ #1,Dk
                    default: jx = {uint16_t(dk << 12 | 0x0591)};
                            setup = {uint16_t(0x303C | dk << 9), uint16_t(kJsrPtr / 4)}; break;  // MOVE.W #,Dk
                    }
                    const bool pushed = f < 5;
                    const uint16_t a = uint16_t(r_.below(7));
                    // LEA's displacement from its extension word to the sub
                    const uint16_t d16 = uint16_t(2 + (pushed ? 2 : 4) + 2 * setup.size() + 2 * (1 + jx.size()) + 2);
                    emit(uint16_t(0x2F08 | a));                 // MOVE.L An,-(A7)
                    emit(uint16_t(0x41FA | a << 9), {d16});     // LEA sub(PC),An
                    if (pushed) emit(uint16_t(0x2F08 | a));     // MOVE.L An,-(A7): the pointer
                    else emit(uint16_t(0x21C8 | a), {uint16_t(kJsrPtr)});   // MOVE.L An,(kJsrPtr).W
                    o_.insert(o_.end(), setup.begin(), setup.end());
                    emit(0x4EB7, jx);                           // JSR ([...])
                    emit(0x6004);                               // BRA.S +4
                    emit(uint16_t(0x5080 | r_.below(8) << 9 | dn)); // sub: ADDQ.L #q,Dn
                    emit(0x4E75);                               // RTS
                    if (pushed) emit(0x588F);                   // ADDQ.L #4,A7
                    emit(uint16_t(0x205F | a << 9));            // MOVEA.L (A7)+,An
                    break;
                }
                if (gFullExt && r_.chance(700)) {
                    // the full format, its target the same sub: (bd.W 4,PC,Dk.W),
                    // (bd.L 6,PC,Dk.W), (PC,Dk.W*2) with a null bd, (bd.W 6,PC)
                    // with the index suppressed
                    switch (r_.below(4)) {
                    case 0: emit(0x4EBB, {uint16_t(dk << 12 | 0x0120), 0x0004}); break;
                    case 1: emit(0x4EBB, {uint16_t(dk << 12 | 0x0130), 0x0000, 0x0006}); break;
                    case 2: emit(0x4EBB, {uint16_t(dk << 12 | 0x0310)}); break;
                    default: emit(0x4EBB, {uint16_t(0x0160), 0x0006}); break;
                    }
                } else
                emit(0x4EBB, {uint16_t(dk << 12 | 0x0002)});// JSR (2,PC,Dk.W) -> +6
                emit(0x6004);                               // BRA.S +4
                emit(uint16_t(0x5080 | r_.below(8) << 9 | dn)); // ADDQ.L #q,Dn
                emit(0x4E75);
            } else if (jk == 5) {
                // JMP through An and an index: An saved, Dk = 2, (2,An,Dk.W) past the ILLEGAL
                const uint16_t dk = uint16_t(r_.below(8));
                emit(uint16_t(0x2F08 | an));                // MOVE.L An,-(A7)
                emit(uint16_t(0x41FA | an << 9), {0x0006}); // LEA (6,PC),An -> +8
                emit(uint16_t(0x7002 | dk << 9));           // MOVEQ #2,Dk
                emit(uint16_t(0x4EF0 | an), {uint16_t(dk << 12 | 0x0002)}); // JMP (2,An,Dk.W) -> +12
                emit(0x4AFC);                               // ILLEGAL (jumped over)
                emit(uint16_t(0x205F | an << 9));           // MOVEA.L (A7)+,An
            } else {
                // An saved, pointed past the ILLEGAL, jumped through, restored
                emit(uint16_t(0x2F08 | an));                // MOVE.L An,-(A7)
                emit(uint16_t(0x41FA | an << 9), {0x0006}); // LEA (6,PC),An -> +8
                if (jk == 2) emit(uint16_t(0x4ED0 | an));   // JMP (An)
                else emit(uint16_t(0x4EE8 | an), {0x0002}); // JMP (2,An)
                emit(0x4AFC);                               // ILLEGAL (jumped over)
                emit(uint16_t(0x205F | an << 9));           // MOVEA.L (A7)+,An
            }
            break;
        }
        case 2: {   // TRAPcc / TRAPcc.W / TRAPV / TRAP #n
            switch (r_.below(4)) {
            case 0: emit(uint16_t(0x50FC | r_.below(16) << 8)); break;
            case 1: emit(uint16_t(0x50FA | r_.below(16) << 8), {r_.w()}); break;
            case 2: emit(0x4E76); break;
            default: { const uint16_t n = uint16_t(r_.below(16)); emit(gALine ? uint16_t(0xA000 | n * 0x111) : uint16_t(0x4E40 | n)); break; }
            }
            break;
        }
        case 3: {   // CMP2 / CHK2 .B/.W/.L <control>,Rn
            const uint16_t m = control(e);
            const uint16_t ext16 = uint16_t(r_.below(16) << 12 | (r_.chance(500) ? 0x800 : 0));
            emit(uint16_t(0x00C0 | r_.below(3) << 9 | m), {ext16}, e);
            break;
        }
        case 4: {   // CAS .B/.W/.L Dc,Du,<memory>
            const uint16_t m = ea(true, false, false, 1, e);
            emit(uint16_t(0x0AC0 | (1 + r_.below(3)) << 9 | m),
                 {uint16_t(r_.below(8) << 6 | r_.below(8))}, e);
            break;
        }
        case 5: {   // PACK / UNPK, register and -(An) forms
            const uint16_t rm = r_.chance(400) ? 0x08 : 0;
            const uint16_t x = rm ? uint16_t(r_.below(7)) : dn;
            const uint16_t y = rm ? uint16_t(r_.below(7)) : uint16_t(r_.below(8));
            emit(uint16_t((r_.chance(500) ? 0x8140 : 0x8180) | y << 9 | rm | x), {r_.w()});
            break;
        }
        case 6: {   // MOVEP .W/.L both directions
            emit(uint16_t(0x0108 | dn << 9 | (4 + r_.below(4)) << 6 | r_.below(7)),
                 {uint16_t(int16_t(r_.below(0x200)) - 0x100)});
            break;
        }
        case 7:     // NBCD <ea>
            emit(uint16_t(0x4800 | ea(false, false, false, 0, e)), e);
            break;
        case 8:     // MOVE16 (Ax)+,(Ay)+ on the 68040; PFLUSHA under --mmu; NOP
            if (gMmu && r_.chance(400)) {
                if (gModel == 30) emit(0xF000, {0x2400});   // PFLUSHA
                else emit(0xF518);                          // PFLUSHA (68040)
            } else if (gModel == 40) emit(uint16_t(0xF620 | r_.below(7)), {uint16_t(0x8000 | r_.below(7) << 12)});
            else emit(0x4E71);
            break;
        case 9: {   // MOVE.L #cacr,D0 ; MOVEC D0,CACR — caches on, off, cleared
            uint32_t v;
            if (gModel == 30) {
                static const uint32_t pick[] = {0, 0x1, 0x9, 0x11, 0x101, 0x0809, 0x3111};
                v = pick[r_.below(sizeof pick / sizeof pick[0])];
            } else {
                static const uint32_t pick[] = {0, 0x8000, 0x80008000u, 0x80000000u};
                // The D-cache only with the architectural model on (--dcache).
                v = gDcache ? pick[r_.below(4)] : pick[r_.below(2)];
            }
            emit(0x203C, {uint16_t(v >> 16), uint16_t(v)});
            emit(0x4E7B, {0x0002});
            break;
        }
        default: {  // LINK.L / UNLK
            const uint16_t an = uint16_t(r_.below(7));
            emit(uint16_t(0x4808 | an), {0xFFFF, uint16_t(-int(4 * r_.below(8)))});
            emit(uint16_t(0x4E58 | an));
            break;
        }
        }
    }

    // --ext2: the locked and alternate-space accesses and the cache/ATC
    // maintenance --ext leaves out. CAS2 through two address registers
    // (MC68030UM-1989 CAS2: Rn bit 15 = A); MOVES after SFC/DFC are loaded
    // with a data or program code; TAS on memory; on the 68040 CINV/CPUSH
    // of every cache/scope and, under --mmu, PFLUSH/PTEST of an An page;
    // on the 68030 under --mmu, PFLUSH by FC and EA and PTESTR level 7.
    // Behind its own flag so every other mode keeps its programs.
    void ext2() {
        std::vector<uint16_t> e;
        const uint16_t an = uint16_t(r_.below(7));
        switch (r_.below(5)) {
        case 0: {   // CAS2.W / CAS2.L Dc1:Dc2,Du1:Du2,(An1):(An2)
            const auto word = [&]() {
                return uint16_t(0x8000 | r_.below(7) << 12 | r_.below(8) << 6 | r_.below(8));
            };
            const uint16_t w1 = word(), w2 = word();
            emit(r_.chance(500) ? 0x0CFC : 0x0EFC, {w1, w2});
            break;
        }
        case 1: {   // MOVEQ #fc,D0; MOVEC D0,SFC; MOVEC D0,DFC; MOVES
            static const uint16_t fcs[] = {1, 2, 5, 6};
            emit(uint16_t(0x7000 | fcs[r_.below(4)]));
            emit(0x4E7B, {0x0000});
            emit(0x4E7B, {0x0001});
            const uint16_t sz = uint16_t(r_.below(3));
            const uint16_t m = ea(true, false, false, sz == 0 ? 1 : sz == 1 ? 2 : 4, e);
            const uint16_t x = uint16_t((r_.chance(500) ? 0x8000 : 0) | r_.below(8) << 12 |
                                        (r_.chance(500) ? 0x0800 : 0));
            emit(uint16_t(0x0E00 | sz << 6 | m), {x}, e);
            break;
        }
        case 2:     // TAS <memory>
            emit(uint16_t(0x4AC0 | ea(true, false, false, 1, e)), e);
            break;
        default:
            if (gModel == 40) {
                if (gMmu && r_.chance(400)) {
                    static const uint16_t ops[] = {0xF500, 0xF508, 0xF548, 0xF568};
                    emit(uint16_t(ops[r_.below(4)] | an));    // PFLUSHN/PFLUSH/PTESTW/PTESTR (An)
                } else {
                    emit(uint16_t(0xF400 | (1 + r_.below(3)) << 6 | (r_.chance(500) ? 0x20 : 0) |
                                  (1 + r_.below(3)) << 3 | an));  // CINV/CPUSH line/page/all
                }
            } else if (gModel == 30 && gMmu) {
                if (r_.chance(500))                               // PFLUSH #fc,#7,(An)
                    emit(uint16_t(0xF010 | an), {uint16_t(0x3800 | 7 << 5 | 0x10 | r_.below(8))});
                else                                              // PTESTR #fc,(An),#7
                    emit(uint16_t(0xF010 | an), {uint16_t(0x8000 | 7 << 10 | 0x0200 | 0x10 | r_.below(8))});
            } else {
                emit(0x4E71);
            }
            break;
        }
    }

private:
    Rng& r_;
    std::vector<uint16_t>& o_;
};

struct Program {
    std::vector<uint16_t> code;      // at base
    uint32_t base = kCode;           // the head (--pagecross: seeded below kCode + $1000)
    uint32_t laps = 0;
    uint32_t bodyEnd = 0;            // word index past the random body
    std::vector<uint32_t> regs;      // D0..D7
};

// --patch ADDR=WORD (repeatable): overwrite a program word after building,
// to replay a self-modified program as plain code.
std::vector<std::pair<uint32_t, uint16_t>> gPatches;
bool gSmc = false;        // --smc: A0..A3 point into the program
bool gIrq = false;        // --irq: IPL changes at slice boundaries
bool gIrqTimed = false;   // --irq-timed: IPL edges at clock deadlines (implies --irq vectors/SR)
// --batch: the engine charges direct instructions itself between device
// deadlines (Engine::setSyncTapsIdle), as the 68040 boards let it; FuzzCpu's
// sync() is exactly the clock advance and the deadline test that charge
// inlines. Without it a direct040/native040 instruction pays through sync().
bool gBatch = false;
bool gSave = false;       // --savestate: continue the translated side on a reloaded core

Program build(uint64_t seed, uint32_t len, uint32_t rawPermille) {
    Rng r{seed * 0x2545F4914F6CDD1Dull + 1};
    Program p;
    p.laps = 2 + r.below(40);
    for (int i = 0; i < 8; i++) {
        switch (r.below(4)) {
        case 0: p.regs.push_back(r.below(16)); break;
        case 1: p.regs.push_back(uint32_t(r.next())); break;
        case 2: p.regs.push_back(0x80000000u >> r.below(32)); break;
        default: p.regs.push_back(uint32_t(int32_t(int16_t(r.w())))); break;
        }
    }
    if (gPageCross) {
        // Words 5 + 3k (k = 0..7) are the MOVEA.L #imm,An of the prologue;
        // the body starts at word 29.
        Rng br{seed * 0x632BE59BD9B4E019ull + 19};
        const uint32_t pick = br.below(8);
        uint32_t off;
        if (pick < 4) off = (br.below(2) ? 0xFF8u : 0xFFAu) - 2 * (5 + 3 * br.below(8));
        else if (pick == 4) off = 0xFFE;
        else off = 0xFFE - 58 - 2 * br.below(100);
        p.base = kCode + off;
    }
    auto& c = p.code;
    auto l = [&](uint32_t v) { c.push_back(uint16_t(v >> 16)); c.push_back(uint16_t(v)); };
    c.push_back(0x53B9); l(kCounter);              // SUBQ.L #1,counter.L
    c.push_back(0x6700); const size_t beq = c.size(); c.push_back(0);  // BEQ.W done
    for (int a = 0; a < 7; a++) {                  // MOVEA.L #ptr,An
        c.push_back(uint16_t(0x207C | a << 9));
        // --smc: pointers into the program itself, so stores rewrite
        // translated code all the time (the write guard's whole job).
        if (gSmc && a < 4) l(p.base + 0x40 + (r.below(0x100) & ~1u));
        else if (gAtcSet) l(kAtcSetBase + 0x10000 * a + (r.below(0x800) & ~1u) + 0x400);
        // --splitpage: A6 starts inside the split page, either side of its window
        else if (gSplitPage && a == 6) l(kSplitPage + (r.below(0x1000) & ~1u));
        else l(kData + (r.below(0x8000) & ~1u) + 0x2000);
    }
    c.push_back(0x2E7C); l(kStack);                // MOVEA.L #stack,A7
    Gen g(r, c);
    for (uint32_t i = 0; i < len; i++) g.one(rawPermille);
    p.bodyEnd = uint32_t(c.size());
    // Pad: a forward branch or a raw word may run past the body end.
    for (int i = 0; i < 8; i++) c.push_back(0x4E71);
    c.push_back(0x4EF9); l(p.base);                // JMP head.L
    const size_t done = c.size();
    c.push_back(0x60FE);                           // done: BRA.S done
    c[beq] = uint16_t((done - beq) * 2);
    for (const auto& [addr, word] : gPatches)
        if (addr >= p.base && (addr - p.base) / 2 < c.size()) c[(addr - p.base) / 2] = word;
    return p;
}

MoiraFpu fpuModelFor(moira::CPUModel model) {
    return !gFpu || model == moira::CPUModel::M68000 || model == moira::CPUModel::M68LC040
               ? MoiraFpu::NONE
         : model == moira::CPUModel::M68030 || model == moira::CPUModel::M68020
             ? MoiraFpu::M68882
                                         : MoiraFpu::M68040;
}

void load(FuzzCpu& cpu, moira::CPUModel model, const Program& p, uint32_t ramSeed) {
    // Only the pages written since the last zeroing: the others are zero
    if (cpu.mem.tracked()) cpu.mem.zeroDirty();
    else std::fill(cpu.mem.begin(), cpu.mem.end(), 0);
    cpu.portReads = 0;          // --devport: one divergence must not leak into later seeds
    // --overlay: every program starts under the overlay, as a board leaves
    // reset (Q605Memory::reset: overlay_ = true, jitMapChanged()).
    if (gOverlay) cpu.raiseOverlay();
    auto put16 = [&](uint32_t a, uint16_t v) { cpu.mem[a] = uint8_t(v >> 8); cpu.mem[a + 1] = uint8_t(v); };
    auto put32 = [&](uint32_t a, uint32_t v) { put16(a, uint16_t(v >> 16)); put16(a + 2, uint16_t(v)); };
    for (uint32_t v = 0; v < 256; v++) put32(v * 4, kHandler);
    put32(0, kStack);
    put32(4, p.base);
    put16(kHandler, 0x4EF9); put32(kHandler + 2, p.base);   // JMP head.L
    // Interrupts (vectors 24..31): count, then RTE to the interrupted code.
    put16(kIrqHandler, 0x52B9); put32(kIrqHandler + 2, kCounter + 4);  // ADDQ.L #1,abs.L
    put16(kIrqHandler + 6, 0x4E73);                                   // RTE
    for (uint32_t v = 24; v < 32; v++) put32(v * 4, kIrqHandler);
    put32(kCounter, p.laps);
    // --vmrte: the virtual-memory pattern. A protection fault's handler
    // makes the data space transparent (68030 PMOVE abs.L,TT0; 68040
    // MOVEC D7,DTT0) and returns with RTE, so the faulted instruction
    // CONTINUES — the 68030 from its format-$B access log (RTE_REPLAY),
    // the 68040 through its format-$7 write-backs and rerun. A budget per
    // program falls back to JMP head for a fault no TT repairs (an address
    // above 16 MB), so a fault never loops on its own RTE.
    if (gVmRte) {
        put32(kCounter + 8, 8);                                       // budget
        uint32_t h = kBerrHandler;
        put16(h, 0x53B9); put32(h + 2, kCounter + 8); h += 6;         // SUBQ.L #1,budget
        put16(h, 0x6B00); put16(h + 2, uint16_t(kHandler - (h + 2))); h += 4;  // BMI.W JMP head
        if (model == moira::CPUModel::M68030) {
            put16(h, 0xF039); put16(h + 2, 0x0800);                   // PMOVE (abs).L,TT0
            put32(h + 4, kCounter + 12); h += 8;
            put32(kCounter + 12, 0x00008114);   // $00xxxxxx, R/W both, user+super data
        } else {
            const uint32_t dtt = 0x0000C000u | (gDcache ? 0x20u : 0u);   // E, S ignored, CM
            put16(h, 0x2E3C); put32(h + 2, dtt); h += 6;              // MOVE.L #dtt,D7
            put16(h, 0x4E7B); put16(h + 2, 0x7006); h += 4;           // MOVEC D7,DTT0
        }
        put16(h, 0x4E73);                                             // RTE
        put32(2 * 4, kBerrHandler);
    }
    // --tracebit: the trace handler counts and returns, so the stacked T1
    // keeps the program traced until an exception throws it back to head
    // (every other vector is JMP head, entered with T clear) or a
    // MOVE-to-SR template clears it.
    if (gTraceBit) {
        put16(kTraceHandler, 0x52B9); put32(kTraceHandler + 2, kCounter + 16);  // ADDQ.L #1,abs.L
        put16(kTraceHandler + 6, 0x4E73);                                      // RTE
        put32(9 * 4, kTraceHandler);
    }
    Rng r{uint64_t(ramSeed) * 0x9E3779B97F4A7C15ull + 7};
    for (uint32_t a = kData; a < kData + 0x20000; a += 8) {
        const uint64_t x = r.next();
        std::memcpy(&cpu.mem[a], &x, 8);
    }
    // --pagecross: logical page L + 1 is physical kCrossPhys, and the pages
    // physically beside the code (L + 1, kCrossPhys - $1000) hold the
    // complement of their logical neighbours (L + 1, L).
    const uint32_t crossPage = (p.base & ~0xFFFu) + 0x1000;
    const auto codePhys = [&](uint32_t a) {
        return gPageCross && (a & ~0xFFFu) == crossPage ? kCrossPhys + (a & 0xFFF) : a;
    };
    for (size_t i = 0; i < p.code.size(); i++) put16(codePhys(uint32_t(p.base + 2 * i)), p.code[i]);
    if (gPageCross)
        for (uint32_t o = 0; o < 0x1000; o++) {
            cpu.mem[crossPage + o] = uint8_t(~cpu.mem[kCrossPhys + o]);
            cpu.mem[kCrossPhys - 0x1000 + o] = uint8_t(~cpu.mem[crossPage - 0x1000 + o]);
        }

    cpu.setModel(model);
    cpu.setFPUModel(fpuModelFor(model));
    cpu.reset();
    cpu.setIPL(0);
    cpu.arm(INT64_MAX, INT64_MAX, 0);
    cpu.setSR(gIrq ? 0x2000 : 0x2700);
    cpu.setISP(kStack);
    cpu.setMSP(kStack - 0x1000);
    cpu.setUSP(kStack - 0x2000);
    cpu.setSP(kStack);
    for (int i = 0; i < 8; i++) cpu.setD(i, p.regs[i]);
    // Only where the model has an FPU: on a 68LC040 the registers are not
    // architectural state, and a save state (--savestate) does not carry
    // them, so a seeded value would differ after the round trip.
    if (gFpu && fpuModelFor(model) != MoiraFpu::NONE) {
        // Finite, zero, denormal-ish, infinity and NaN patterns from the seed.
        Rng fr{uint64_t(ramSeed) * 0xD6E8FEB86659FD93ull + 11};
        for (int i = 0; i < 8; i++) {
            uint32_t w[3];
            const uint32_t kind = fr.below(8);
            const uint32_t exp = kind == 0 ? 0 : kind == 1 ? 0x7FFF
                               : 0x3FFF + int32_t(fr.below(64)) - 32;
            w[0] = (fr.below(2) << 15 | exp) << 16;
            w[1] = kind == 0 && fr.chance(500) ? 0 : uint32_t(fr.next()) | (kind >= 2 ? 0x80000000u : 0);
            w[2] = uint32_t(fr.next());
            cpu.setFP(i, w);
        }
        cpu.setFPCR(0);
        cpu.setFPSR(0);
        cpu.setFPIAR(0);
    }
    for (int i = 0; i < 7; i++) cpu.setA(i, kData);
    cpu.setVBR(0);
    cpu.setCACR(gDcache && model >= moira::CPUModel::M68EC040 ? 0x80008000 : 0);
    if (gIcache) {
        // [B] MC68030UM 6.3.1 (CACR): WA 13, DBE 12, ED 8, IBE 4, FI 1, EI 0.
        // $3111 is what the System runs an LC II with; $0003 is frozen.
        static constexpr uint32_t kCacr[] = {0x3111, 0x3111, 0x3111, 0x3111, 0x3111, 0x3111, 0x3111, 0x3111,
                                             0x0111, 0x0111, 0x0111, 0x0001, 0x0001, 0x0001, 0x0003, 0x0000};
        Rng cr{uint64_t(ramSeed) * 0xC2B2AE3D27D4EB4Full + 19};
        const uint32_t cacr = kCacr[cr.below(16)];
        cpu.setCACR(cacr);
        gIcacheOn += (cacr & 3) == 1;
    }
    if (gMmu) {
        // Identity map of the 16 MB bus through real descriptors, so every
        // access goes through the ATC, table walks and U/M write-backs.
        // Above 16 MB nothing is mapped: those accesses now take a page
        // fault (vector 2) where the plain bus mirrored them.
        constexpr uint32_t kTables = 0x00800000;
        // The pages holding the tables are write-protected (W). A random
        // store that cleared a descriptor's resident bit without PFLUSH
        // left the interpreter running on its ATC entry, as silicon would,
        // while a core restored from a save state — whose ATC is a derived
        // cache, flushed on load (MoiraState.h) — walked the broken table
        // and faulted (--sys --mmu --smc --savestate, 68040 seed 511). Such
        // a guest is broken on hardware too; the harness keeps it out.
        // The MMU's own U/M write-backs are not subject to W.
        // --mmupage: a seeded page size. The engine's DTLB maps 4 KB
        // slices: a larger page fills as independent slices, a smaller one
        // is refused (JitEngine::fillDtlb), and the code window bounds
        // itself by the page — three shapes the 4 KB default never shows.
        // The 68030's TC takes any size from 256 bytes to 32 KB; the
        // System on an LC II does not pick 4 KB. [B] MC68030UM-1989 §9.7.1
        // (TC: PS 23-20, IS 19-16, TIA-TID); MC68040UM §3.1.2 (TC: P, 8 KB).
        Rng pg{uint64_t(ramSeed) * 0x8EBC6AF09C88C6E3ull + 17};
        static constexpr uint32_t kPs030[] = {8, 10, 12, 13, 15};
        const uint32_t ps030 = gMmuPage ? kPs030[pg.below(5)] : 12;
        const bool page8k040 = gMmuPage && pg.below(2) != 0;
        const uint32_t tib = 20 - ps030;                 // IS 8 + TIA 4 + TIB + PS = 32
        const uint32_t tableBytes030 = std::max(4u << tib, 0x400u);
        const uint32_t tablesEnd = kTables + 0x1000 + 16 * std::max(tableBytes030, 0x1000u);
        const auto tablePage = [&](uint32_t page) {
            return page >= kTables && page < std::max(tablesEnd, kTables + 0x11000);
        };
        // --mmuprot: a seeded quarter of the data and stack pages
        // ($10000-$3FFFF) become write-protected, and on the 68040 another
        // quarter supervisor-only (S, bit 7), so user-mode code (--sys) and
        // stores take access faults in the middle of generated blocks — the
        // protection the translator's DTLB tags and refusals must honour.
        // The code page, the vectors and the tables stay plain.
        Rng pr{uint64_t(ramSeed) * 0xA0761D6478BD642Full + 5};
        const auto protBits = [&](uint32_t page, bool m040) -> uint32_t {
            if (!gMmuProt || page < 0x10000 || page >= 0x40000) return 0;
            const uint32_t roll = pr.below(8);
            if (roll < 2) return 4;                          // W: write-protected
            if (m040 && roll < 4) return 0x80;               // S: supervisor only
            return 0;
        };
        if (model == moira::CPUModel::M68030) {
            // TC: E, PS 4 KB, IS 8, TIA 4, TIB 8 (8+4+8+12 = 32). Level A:
            // sixteen short table descriptors; level B: 256 short page
            // descriptors of 4 KB each. Seed parity picks one 1 MB
            // early-termination descriptor for the first megabyte instead,
            // so both walk shapes are judged.
            for (uint32_t i = 0; i < 16; i++) {
                const uint32_t tb = kTables + 0x1000 + tableBytes030 * i;
                put32(kTables + 4 * i, tb | 2);
                for (uint32_t j = 0; j < (1u << tib); j++) {
                    const uint32_t page = i << 20 | j << ps030;
                    put32(tb + 4 * j, page | (tablePage(page) ? 4 : 0) | protBits(page, false) | 1);
                }
            }
            if (ramSeed & 1) put32(kTables, 1);
            cpu.setCRP(0x7FFF000200000000ull | kTables);
            cpu.setSRP(0);
            // --mmutt: one seeded TT register over the whole 16 MB ($00xxxxxx,
            // base and mask 0), enabled for a seeded subset of accesses —
            // writes only, or reads and writes; user data, supervisor data,
            // or every function code. A matching access bypasses the tables,
            // so --mmuprot's write protection holds only for the others:
            // the translator's DTLB must key its tags on what the TT matched.
            // [B] MC68030UM-1989 §9.7.3 — TTx: base 31-24, mask 23-16, E 15,
            // CI 10, R/W 9, RWM 8, FC base 6-4, FC mask 2-0.
            uint32_t tt = 0;
            if (gMmuTt) {
                Rng tr{uint64_t(ramSeed) * 0xE7037ED1A0B428DBull + 11};
                static constexpr uint32_t kFc[] = {
                    1u << 4,                 // user data
                    5u << 4,                 // supervisor data
                    1u << 4 | 4u,            // user and supervisor data
                    7u,                      // every function code
                };
                static constexpr uint32_t kDir[] = {
                    0x0000u,                 // RWM 0, R/W 0: writes only
                    0x0200u,                 // RWM 0, R/W 1: reads only
                    0x0100u,                 // RWM 1: both directions
                };
                if (tr.below(5) != 0) {
                    tt = 0x8000u | kFc[tr.below(4)] | kDir[tr.below(3)];
                    if (tr.below(4) == 0) tt |= 0x0400u;      // CI
                }
                const bool second = tr.below(2) != 0;
                cpu.setTT0(second ? 0 : tt);
                cpu.setTT1(second ? tt : 0);
                if (std::getenv("FUZZ_LOG_SLICES"))
                    std::printf("    [mmutt] TT0=%08X TT1=%08X\n", cpu.getTT0(), cpu.getTT1());
            } else {
                cpu.setTT0(0);
                cpu.setTT1(0);
            }
            cpu.setTC(0x80000000u | ps030 << 20 | 8u << 16 | 4u << 12 | tib << 8);
            if (gMmuPage && std::getenv("FUZZ_LOG_SLICES"))
                std::printf("    [mmupage] TC=%08X (%u-byte pages)\n", cpu.getTC(), 1u << ps030);
        } else {
            // 68040, 4 KB pages: root (512 B) -> one pointer table (512 B)
            // -> 64 page tables (256 B each) of 64 resident pages.
            const uint32_t root = kTables, ptr = kTables + 0x200, pages = kTables + 0x1000;
            const uint32_t cm = gDcache ? 0x20 : 0;   // copyback when the caches are modelled
            put32(root, ptr | 2);
            // 8 KB pages: 32 descriptors per page table instead of 64.
            const uint32_t pshift = page8k040 ? 13 : 12;
            for (uint32_t j = 0; j < 64; j++) {
                put32(ptr + 4 * j, (pages + 0x100 * j) | 2);
                for (uint32_t k = 0; k < (1u << (18 - pshift)); k++) {
                    const uint32_t page = (j << 18) | (k << pshift);
                    put32(pages + 0x100 * j + 4 * k,
                          page | cm | (tablePage(page) ? 4 : 0) | protBits(page, true) | 1);
                }
            }
            if (gPageCross) {   // 4 KB pages only (main refuses --mmupage, --tcflip)
                const auto desc = [&](uint32_t page) { return pages + 0x100 * (page >> 18) + 4 * ((page >> 12) & 63); };
                put32(desc(crossPage), kCrossPhys | cm | 1);
                put32(desc(kCrossPhys), crossPage | cm | 1);
            }
            cpu.setITT0(0); cpu.setITT1(0); cpu.setDTT0(0); cpu.setDTT1(0);
            // --mmutt: seeded DTTx/ITTx over the whole 16 MB, user-only,
            // supervisor-only or both; a data one sometimes write-protected
            // (W) or cache-inhibited. Matching accesses bypass the tables
            // and --mmuprot's page protection.
            // [B] MC68040UM §3.1.3 — base 31-24, mask 23-16, E 15, S 14-13
            // (00 user, 01 supervisor, 1x ignore), U 9-8, CM 6-5, W 2.
            if (gMmuTt) {
                Rng tr{uint64_t(ramSeed) * 0xE7037ED1A0B428DBull + 13};
                const auto oneTt = [&](bool data) -> uint32_t {
                    if (tr.below(3) == 0) return 0;
                    uint32_t v = 0x8000u | (tr.below(3) << 13);
                    if (data) {
                        if (tr.below(4) == 0) v |= 4;         // W
                        v |= tr.below(4) == 0 ? 0x40u : cm;   // CM: serialized, else as the pages
                    } else {
                        v |= cm;
                    }
                    return v;
                };
                const uint32_t d = oneTt(true), i = oneTt(false);
                if (tr.below(2)) cpu.setDTT0(d); else cpu.setDTT1(d);
                if (tr.below(2)) cpu.setITT0(i); else cpu.setITT1(i);
            }
            cpu.setURP040(root);
            cpu.setSRP040(root);
            cpu.setTC040(page8k040 ? 0xC000 : 0x8000);
        }
    }
    cpu.setPC(p.base);
    cpu.setPC0(p.base);
    cpu.setIRD(p.code[0]);
    cpu.setIRC(p.code[1]);
}

}  // namespace

namespace jit {
// The engine's guard map, for the two checks below (JitEngine.h befriends it)
struct EngineGuardIndexProbe {
    // CodeGuard::live's invariant (JitGuard.h): never false while a slice
    // is marked, or note() skips the map and a store into translated code
    // evicts nothing.
    static bool liveCovers(const Engine& e) {
        if (e.guard_.pageMap != (e.pageMap_.empty() ? nullptr : e.pageMap_.data())) return false;
        if (e.guard_.live || !e.useBlocks_) return true;   // no block cache: nothing marks
        for (uint8_t mark : e.pageMap_)
            if (mark) return false;
        return true;
    }
    static bool marked(const Engine& e, uint32_t phys) {
        const uint32_t slice = phys >> CodeGuard::kShift;
        return slice < e.pageMap_.size() && e.pageMap_[slice] != 0;
    }
    // The engine's own backend instance (a native backend's clone)
    static Backend* backend(Engine& e) { return e.backend_; }
};
}  // namespace jit

namespace {

// Run by every set before its seeds, the block cache on whatever the set's
// backend: a block in each of two slices, the first evicted by stores into
// its own code, so its slice empties while the second stays marked; then
// CodeGuard::live must still be set, and a store into the second block's
// code must still evict it. What a stale `live` would break (cleared with
// one slice, or never set), and what the comparisons cannot see: threaded
// and direct040 run a block's live words, so a block the guard missed
// leaves the architectural state right (JitGuard.h § live). The program
// must also run the new instruction. Returns 0 when it held, 1 when it
// failed (with `why`), 2 when the family has no execution engine to judge
// (the 68000 and 68020: Engine::executionAvailable(), setEnabled refuses).
// An engine that runs and records no block in both slices is a failure:
// the preflight must not pass by proving nothing.
int guardLivePreflight(moira::CPUModel m, uint32_t family, jit::ResolvedConfig config,
                       std::string& why) {
    config.blockCache = config.blockCacheExplicit = true;
    config.hot = 1;
    config.hotExplicit = true;
    constexpr uint32_t kA = kCode, kB = kCode + 0x1000;   // two slices, two pages
    auto cpu = std::make_unique<FuzzCpu>();
    auto put16 = [&](uint32_t a, uint16_t v) { cpu->mem[a] = uint8_t(v >> 8); cpu->mem[a + 1] = uint8_t(v); };
    auto put32 = [&](uint32_t a, uint32_t v) { put16(a, uint16_t(v >> 16)); put16(a + 2, uint16_t(v)); };
    for (uint32_t v = 0; v < 256; v++) put32(v * 4, kHandler);
    put32(0, kStack);
    put32(4, kA);
    put16(kHandler, 0x4EF9); put32(kHandler + 2, kA);          // JMP A.L
    put16(kA + 0, 0x743F);                                     // MOVEQ #63,D2
    put16(kA + 2, 0x5280);                                     // ADDQ.L #1,D0
    put16(kA + 4, 0x51CA); put16(kA + 6, 0xFFFC);              // DBRA D2,A+2
    put16(kA + 8, 0x4EF9); put32(kA + 10, kB);                 // JMP B.L
    put16(kB + 0, 0x5281);                                     // ADDQ.L #1,D1
    put16(kB + 2, 0x60FC);                                     // BRA.S B
    put16(kB + 4, 0x4E71); put16(kB + 6, 0x4E71);
    cpu->setModel(m);
    cpu->setFPUModel(fpuModelFor(m));
    cpu->reset();
    cpu->setIPL(0);
    cpu->setSR(0x2700);
    cpu->setPC(kA);
    cpu->setPC0(kA);
    cpu->setIRD(0x743F);
    cpu->setIRC(0x5280);
    cpu->setFetchWindow(config.fetchWindow);
    const auto engine = std::make_unique<jit::Engine>(*cpu, hooks(cpu.get()), family, config);
    jit::Engine& e = *engine;
    if (!e.executionAvailable()) {
        why = "no execution engine for this family";
        return 2;
    }
    e.setEnabled(true);
    // A host store, as a board's write8/write16 makes it: the bytes, then the note
    const auto store = [&](uint32_t a, uint16_t v) {
        put16(a, v);
        if (cpu->guard) cpu->guard->note(a, 2);
    };
    e.executeUntil(cpu->getClock() + 4000);    // A's loop, then B's
    for (int i = 0; i < 4 && !jit::EngineGuardIndexProbe::marked(e, kA + 2); i++) {
        // the first visit may only arm the window: visit A's loop again
        cpu->setPC(kA); cpu->setPC0(kA); cpu->setIRD(0x743F); cpu->setIRC(0x5280);
        e.executeUntil(cpu->getClock() + 4000);
    }
    if (!jit::EngineGuardIndexProbe::marked(e, kA + 2) || !jit::EngineGuardIndexProbe::marked(e, kB)) {
        why = "the engine recorded no block in both slices";
        return 1;
    }
    // Every word of A rewritten with itself (a redundant store is still a
    // guard hit), so every block A recorded is evicted, from B's loop
    for (uint32_t a = kA; a < kA + 14; a += 2)
        store(a, uint16_t(cpu->mem[a] << 8 | cpu->mem[a + 1]));
    e.executeUntil(cpu->getClock() + 200);     // the guard is serviced
    if (jit::EngineGuardIndexProbe::marked(e, kA + 2) || !jit::EngineGuardIndexProbe::marked(e, kB)) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "the store into A's code did not evict A alone (A %d B %d pc %08X blocks %llu evictions %llu)",
                      int(jit::EngineGuardIndexProbe::marked(e, kA + 2)), int(jit::EngineGuardIndexProbe::marked(e, kB)),
                      cpu->getPC0(), (unsigned long long)e.stats().snapshot().blocksCompiled,
                      (unsigned long long)e.stats().snapshot().evictions);
        why = buf;
        return 1;
    }
    if (!jit::EngineGuardIndexProbe::liveCovers(e)) {
        why = "CodeGuard::live false while B's slice is marked";
        return 1;
    }
    cpu->setD(3, 0);
    const uint64_t evicted = e.stats().snapshot().evictions;
    store(kB, 0x762A);                         // MOVEQ #42,D3 in place of ADDQ.L #1,D1
    const uint32_t d1 = cpu->getD(1);
    e.executeUntil(cpu->getClock() + 2000);
    if (e.stats().snapshot().evictions == evicted) {
        why = "the store into B's code evicted nothing";
        return 1;
    }
    if (cpu->getD(3) != 42) {
        char buf[120];
        std::snprintf(buf, sizeof buf, "B ran its recorded code after a store into it (D3=$%X, D1 +%u)",
                      cpu->getD(3), cpu->getD(1) - d1);
        why = buf;
        return 1;
    }
    return 0;
}

bool same(FuzzCpu& a, FuzzCpu& b, std::string& why) {
    char buf[160];
    auto diff = [&](const char* what, unsigned long long x, unsigned long long y) {
        std::snprintf(buf, sizeof buf, "%s interp $%llX jit $%llX", what, x, y);
        why = buf;
        return false;
    };
    if (a.portReads != b.portReads) return diff("device-port reads", a.portReads, b.portReads);
    if (a.overlayUp != b.overlayUp) return diff("overlay up", a.overlayUp, b.overlayUp);
    if (a.overlayLatch != b.overlayLatch) return diff("overlay latch", a.overlayLatch, b.overlayLatch);
    if (a.getPC0() != b.getPC0()) return diff("PC", a.getPC0(), b.getPC0());
    if (a.getClock() != b.getClock()) return diff("clock", a.getClock(), b.getClock());
    for (int i = 0; i < 8; i++)
        if (a.getD(i) != b.getD(i)) { char w[3] = {'D', char('0' + i), 0}; return diff(w, a.getD(i), b.getD(i)); }
    for (int i = 0; i < 7; i++)
        if (a.getA(i) != b.getA(i)) { char w[3] = {'A', char('0' + i), 0}; return diff(w, a.getA(i), b.getA(i)); }
    if (a.getSP() != b.getSP()) return diff("A7", a.getSP(), b.getSP());
    if (a.getUSP() != b.getUSP()) return diff("USP", a.getUSP(), b.getUSP());
    if (a.getISP() != b.getISP()) return diff("ISP", a.getISP(), b.getISP());
    if (a.getMSP() != b.getMSP()) return diff("MSP", a.getMSP(), b.getMSP());
    if (a.getSR() != b.getSR()) return diff("SR", a.getSR(), b.getSR());
    if (a.getIRD() != b.getIRD()) return diff("IRD", a.getIRD(), b.getIRD());
    if (a.getIRC() != b.getIRC()) return diff("IRC", a.getIRC(), b.getIRC());
    if (a.isHalted() != b.isHalted()) return diff("halted", a.isHalted(), b.isHalted());
    if (a.getVBR() != b.getVBR()) return diff("VBR", a.getVBR(), b.getVBR());
    if (a.getCACR() != b.getCACR()) return diff("CACR", a.getCACR(), b.getCACR());
    if (a.getTC() != b.getTC()) return diff("TC", a.getTC(), b.getTC());
    if (a.getTC040() != b.getTC040()) return diff("TC040", a.getTC040(), b.getTC040());
    if (gFpu && a.getFPUModel() != MoiraFpu::NONE) {
        for (int i = 0; i < 8; i++) {
            uint32_t x[3], y[3];
            a.getFP(i, x); b.getFP(i, y);
            for (int j = 0; j < 3; j++)
                if (x[j] != y[j]) {
                    char w[12];
                    std::snprintf(w, sizeof w, "FP%d.%d", i, j);
                    return diff(w, x[j], y[j]);
                }
        }
        if (a.getFPCR() != b.getFPCR()) return diff("FPCR", a.getFPCR(), b.getFPCR());
        if (a.getFPSR() != b.getFPSR()) return diff("FPSR", a.getFPSR(), b.getFPSR());
        if (a.getFPIAR() != b.getFPIAR()) return diff("FPIAR", a.getFPIAR(), b.getFPIAR());
    }
    if (size_t i = 0; !sameRam(a, b, i, false))
        return diff("RAM byte", i, (unsigned long long)a.mem[i] << 8 | b.mem[i]);
    // Last, the whole core as his serialize() passes it: the 68030 caches
    // with their lines and the fetch latch, the ATCs with their history
    // bits, the cycle budget, the restart record. Named fields come first
    // so that a divergence there keeps its name.
    // pomChecksumKeepingWindow: the translated side's 68040 fetch window
    // (queue patch 19) outlives the digest, as it would outlive no digest.
    const auto ca = a.pomChecksumKeepingWindow(), cb = b.pomChecksumKeepingWindow();
    if (ca != cb) return diff("core checksum", ca, cb);
    return true;
}

// The deadline handler of the flush-in-run preflight: a flush asked from
// inside a native run (the handler runs from the run's exit), each call's
// drop counter sampled around it
struct FlushInRun {
    jit::Engine* engine = nullptr;
    jit::Backend* backend = nullptr;
    FuzzCpu* cpu = nullptr;
    uint64_t calls = 0, inRun = 0, early = 0;
};
FlushInRun gFlushInRun;
void flushInRunDue(moira::Moira*) {
    FlushInRun& f = gFlushInRun;
    const auto before = f.backend->codeCounters();
    f.engine->flushAll();
    const auto after = f.backend->codeCounters();
    f.calls++;
    if (after.deferred != before.deferred) {
        f.inRun++;
        if (after.flushes != before.flushes) f.early++;   // dropped under the run
    }
    f.cpu->deadline = f.cpu->getClock() + 150;
}

// Run by every set before its seeds, for the backends that compile runs
// (testjit::compilesRuns: a run is the host frame a flush could free): a loop compiled into a run whose
// deadline handler calls Engine::flushAll() at every deadline. The backend
// must carry no drop out while the run is on the host stack (its exit still
// reads the run's posts, tryRun its record), carry every one out by the
// time the run returns, and the program must run as the interpreter runs
// it. Release builds see no use after free, so the drop counter decides:
// it must not move inside the handler. Returns 0 when it held, 1 when it
// failed (with `why`), 2 when the backend is not judged.
int flushInRunPreflight(moira::CPUModel m, uint32_t family, jit::ResolvedConfig config,
                        std::string& why) {
    config.hot = 1;
    config.hotExplicit = true;
    auto ref = std::make_unique<FuzzCpu>();
    auto nat = std::make_unique<FuzzCpu>();
    for (FuzzCpu* c : {ref.get(), nat.get()}) {
        auto put16 = [&](uint32_t a, uint16_t v) { c->mem[a] = uint8_t(v >> 8); c->mem[a + 1] = uint8_t(v); };
        auto put32 = [&](uint32_t a, uint32_t v) { put16(a, uint16_t(v >> 16)); put16(a + 2, uint16_t(v)); };
        for (uint32_t v = 0; v < 256; v++) put32(v * 4, kHandler);
        put32(0, kStack);
        put32(4, kCode);
        put16(kHandler, 0x4EF9); put32(kHandler + 2, kCode);   // JMP kCode.L
        put16(kCode + 0, 0x5280);                              // ADDQ.L #1,D0
        put16(kCode + 2, 0x5281);                              // ADDQ.L #1,D1
        put16(kCode + 4, 0x60FA);                              // BRA.S kCode
        put16(kCode + 6, 0x4E71); put16(kCode + 8, 0x4E71);
        c->setModel(m);
        c->setFPUModel(fpuModelFor(m));
        c->reset();
        c->setIPL(0);
        c->setSR(0x2700);
        c->setPC(kCode);
        c->setPC0(kCode);
        c->setIRD(0x5280);
        c->setIRC(0x5281);
        if (m == moira::CPUModel::M68030) c->setCACR(1);   // its runs need the instruction cache on
        c->setFetchWindow(config.fetchWindow);
    }
    const auto engine = std::make_unique<jit::Engine>(*nat, hooks(nat.get()), family, config);
    jit::Engine& e = *engine;
    if (!e.executionAvailable() || !testjit::compilesRuns(e.backendName())) {
        why = std::string("backend ") + e.backendName();
        return 2;
    }
    e.setEnabled(true);
    e.setPeriphDeadline(&nat->deadline, &flushInRunDue);
    e.setSyncTapsIdle([](void*) { return true; }, nat.get());
    gFlushInRun = FlushInRun{&e, jit::EngineGuardIndexProbe::backend(e), nat.get()};
    const uint64_t flushes0 = gFlushInRun.backend->codeCounters().flushes;
    nat->deadline = nat->getClock() + 150;
    if (ref->mem.tracked()) closeImages(*ref, *nat);   // the audit's first copies
    moira::i64 target = ref->getClock();
    for (int k = 0; k < 40; k++) {
        target += 1000;
        ref->executeUntil(target);
        e.executeUntil(target);
        const FlushInRun& f = gFlushInRun;
        const uint64_t done = f.backend->codeCounters().flushes - flushes0;
        char buf[200];
        if (f.early) {
            std::snprintf(buf, sizeof buf, "%llu of %llu flushes asked inside a run were carried out under it",
                          (unsigned long long)f.early, (unsigned long long)f.inRun);
            why = buf;
            return 1;
        }
        if (done != f.calls) {
            std::snprintf(buf, sizeof buf, "%llu flushes asked, %llu carried out once the runs returned",
                          (unsigned long long)f.calls, (unsigned long long)done);
            why = buf;
            return 1;
        }
        if (!same(*ref, *nat, why)) {
            why = "after a flush inside a run: " + why;
            return 1;
        }
    }
    if (gFlushInRun.inRun < 10) {
        why = "the handler ran inside a run " + std::to_string(gFlushInRun.inRun) + " times of " +
              std::to_string(gFlushInRun.calls) + ": nothing proved";
        return 1;
    }
    why = std::to_string(gFlushInRun.inRun) + " of " + std::to_string(gFlushInRun.calls) + " inside a run";
    return 0;
}

// Engine counters summed across the engines a --savestate run replaces.
struct Totals {
    unsigned long long blocksCompiled = 0, blocksRun = 0, instrs = 0,
                       slowInstrs = 0, windowInstrs = 0, traceInstrs = 0;
    void add(const jit::Engine& e) {
        const auto s = e.stats().snapshot();
        blocksCompiled += s.blocksCompiled; blocksRun += s.blocksRun;
        instrs += s.instrs; slowInstrs += s.slowInstrs;
        windowInstrs += s.windowInstrs; traceInstrs += s.traceInstrs;
    }
};

}  // namespace

int main(int argc, char** argv) {
    // A crash keeps every line before it. [B] Microsoft's setvbuf reference:
    // the UCRT has no line buffering (_IOLBF is full buffering) and takes a
    // size below 2 for an invalid parameter, which ends the process with
    // 0xc0000409 before main's first line: stdout is unbuffered there.
#if defined(_WIN32)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#else
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
#endif
    GuestRam::start();   // before the first image
    gAudit.on = GuestRam::tracking() && std::getenv("FUZZ_AUDIT_WRITES");
    int model = 40;
    uint64_t seeds = 200, first = 1;
    uint32_t len = 48, raw = 30, slices = 4;
    std::vector<uint64_t> extra;
    long long budget = 200000;
    bool verbose = false, traceAll = false, shrink = false, bisect = false, watchJit = false, progress = false, stats = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto num = [&]() { return i + 1 < argc ? std::strtoull(argv[++i], nullptr, 0) : 0ull; };
        if (a == "--model") model = int(num());
        else if (a == "--seeds") seeds = num();
        else if (a == "--codebytes") gCodeBytes = size_t(num());
        else if (a == "--first") first = num();
        else if (a == "--len") len = uint32_t(num());
        else if (a == "--raw") raw = uint32_t(num());
        else if (a == "--slices") slices = uint32_t(num());
        else if (a == "--budget") budget = (long long)num();
        else if (a == "-v") verbose = true;
        else if (a == "--shrink") shrink = true;
        else if (a == "--bisect") bisect = true;
        else if (a == "--watch-jit") watchJit = true;
        else if (a == "--progress") progress = true;
        else if (a == "--smc") gSmc = true;
        else if (a == "--irq") gIrq = true;
        else if (a == "--irq-timed") gIrq = gIrqTimed = true;
        else if (a == "--batch") gBatch = true;
        else if (a == "--fpu") gFpu = true;
        else if (a == "--ext") gExt = true;
        else if (a == "--ext2") gExt2 = true;
        else if (a == "--lc040") gLc040 = true;
        else if (a == "--sys") gSys = true;
        else if (a == "--fpexc") gFpu = gFpExc = true;
        else if (a == "--fpmem") gFpu = gFpMem = true;
        else if (a == "--savestate") gSave = true;
        else if (a == "--dcache") {
            // The fork's architectural 68040 cache model is not on Dirk
            // Hoffmann's core (CLAUDE.md, JIT policy); its gates are held.
            std::printf("jit_program_fuzz: --dcache needs the 68040 cache "
                        "model, which this core does not have\n");
            return 2;
        }
        else if (a == "--mmu") gMmu = true;
        else if (a == "--mmuprot") gMmu = gMmuProt = true;
        else if (a == "--mmutt") gMmu = gMmuTt = true;
        else if (a == "--mmupage") gMmu = gMmuPage = true;
        else if (a == "--atcset") gMmu = gAtcSet = true;
        else if (a == "--tcflip") gMmu = gTcFlip = true;
        else if (a == "--debt") gDebt = true;
        else if (a == "--fullext") gFullExt = true;
        else if (a == "--aline") gALine = true;
        else if (a == "--ticks") FuzzCpu::ticks = true;
        else if (a == "--icache") gIcache = true;
        else if (a == "--vmrte") gMmu = gMmuProt = gVmRte = true;
        else if (a == "--tracebit") gTraceBit = true;
        else if (a == "--t0only") gTraceBit = gT0Only = true;
        else if (a == "--devport") gDevPort = true;
        else if (a == "--splitpage") gSplitPage = true;
        else if (a == "--overlay") gOverlay = true;
        else if (a == "--overlaynow") gOverlay = gOverlayNow = true;
        else if (a == "--pagecross") gMmu = gPageCross = true;
        else if (a == "--stats") stats = true;
        else if (a == "--extra" && i + 1 < argc) {
            // Comma-separated seeds run after the range: the regressions.
            for (char* q = argv[++i]; *q;) {
                char* end = nullptr;
                extra.push_back(std::strtoull(q, &end, 0));
                q = *end ? end + 1 : end;
            }
        }
        else if (a == "--patch" && i + 1 < argc) {
            char* end = nullptr;
            const uint32_t addr = uint32_t(std::strtoul(argv[++i], &end, 16));
            gPatches.push_back({addr, uint16_t(std::strtoul(end + 1, nullptr, 16))});
        }
        else if (a == "--trace") verbose = traceAll = true;
        else { std::fprintf(stderr, "unknown argument %s\n", a.c_str()); return 2; }
    }
    // --vmrte's handler opens a TT over the whole data space, the page
    // tables included, so random stores can rewrite descriptors. The
    // interpreter keeps running on its ATC entries, as silicon would; a
    // core reloaded from a save state flushes them and walks the broken
    // tables (the seed-511 hazard the tables' write protection exists for).
    // Such a guest is broken on hardware too: the combination is refused.
    if (gVmRte && gSave) {
        std::fprintf(stderr, "--vmrte cannot combine with --savestate\n");
        return 2;
    }
    if (gPageCross && (model != 40 || gMmuPage || gTcFlip)) {
        std::fprintf(stderr, "--pagecross needs --model 40 and 4 KB pages (no --mmupage, --tcflip)\n");
        return 2;
    }
    if (gAtcSet && (model != 40 || gMmuPage || gTcFlip)) {
        std::fprintf(stderr, "--atcset needs --model 40 and 4 KB pages (no --mmupage, --tcflip)\n");
        return 2;
    }
    if (gIcache && model != 30) {
        std::fprintf(stderr, "--icache needs --model 30\n");
        return 2;
    }
    gModel = model;
    if ((model != 0 && model != 20 && model != 30 && model != 40) || slices == 0) {
        std::fprintf(stderr, "bad --model/--slices\n");
        return 2;
    }
    const moira::CPUModel m = model == 0 ? moira::CPUModel::M68000
                         : model == 20 ? moira::CPUModel::M68020
                         : model == 30 ? moira::CPUModel::M68030
                         : gFpu && !gLc040 ? moira::CPUModel::M68040 : moira::CPUModel::M68LC040;
    // --lc040: the Quadra 605 / LC 475 CPU. --fpu still generates the FPU
    // templates, and every one of them takes the 68LC040's F-line (vector
    // 11, format $4 with the EA) — inside blocks, under the MMU, across
    // save states — instead of executing.
    const uint32_t family = model == 0 ? jit::kGuest68000
                          : model == 20 ? jit::kGuest68020
                          : model == 30 ? jit::kGuest68030 : jit::kGuest68040;

    auto ref = std::make_unique<FuzzCpu>();
    auto nat = std::make_unique<FuzzCpu>();
    ref->setModel(m);
    nat->setModel(m);
    const jit::ResolvedConfig config = testjit::resolveFromEnvironment();
    auto makeEngine = [&](FuzzCpu& cpu) {
        auto e = std::make_unique<jit::Engine>(cpu, hooks(&cpu), family, config);
        if (gCodeBytes) jit::EngineGuardIndexProbe::backend(*e)->setCodeBytes(gCodeBytes);
        e->setEnabled(true);
        if (gIrqTimed || gBatch)
            e->setPeriphDeadline(&cpu.deadline, [](moira::Moira* c) {
                static_cast<FuzzCpu*>(c)->serviceEvents();
            });
        if (gBatch) e->setSyncTapsIdle([](void*) { return true; }, &cpu);
        return e;
    };
    {
        std::string why;
        const int held = guardLivePreflight(m, family, config, why);
        if (held == 1) {
            std::printf("[jit_program_fuzz] FAIL: write-guard preflight: %s\n", why.c_str());
            return 1;
        }
        std::printf("[jit_program_fuzz] write-guard preflight: %s\n",
                    held == 0 ? "held" : ("not judged, " + why).c_str());
    }
    {
        std::string why;
        const int held = flushInRunPreflight(m, family, config, why);
        if (held == 1) {
            std::printf("[jit_program_fuzz] FAIL: flush-in-run preflight: %s\n", why.c_str());
            return 1;
        }
        std::printf("[jit_program_fuzz] flush-in-run preflight: %s%s\n", held == 0 ? "held, " : "not judged, ",
                    why.c_str());
    }
    auto engine = makeEngine(*nat);
    nat->setFetchWindow(config.fetchWindow);
    if (!std::getenv("FUZZ_CACR_FLUSH") || std::strcmp(std::getenv("FUZZ_CACR_FLUSH"), "0") != 0)
        nat->onCacr = [](FuzzCpu&) { if (gEngine) gEngine->flushAll(); };
    if (std::getenv("FUZZ_LOG_SLICES")) { ref->logTag = "interp"; nat->logTag = "jit   "; }
    gEngine = engine.get();
    gNat = nat.get();
#if !defined(_WIN32)
    {
        struct sigaction sa {};
        sa.sa_sigaction = onCrash;
        sa.sa_flags = SA_SIGINFO;
#if FUZZ_TRACK_WRITES
        if (GuestRam::tracking()) sa.sa_sigaction = onSegv;   // GuestRam's stores first
#endif
        sigaction(SIGBUS, &sa, nullptr);
        sigaction(SIGSEGV, &sa, nullptr);
        sa.sa_sigaction = onCrash;
        sigaction(SIGTERM, &sa, nullptr);   // `timeout` on a wedged run: print where
    }
#endif
    std::printf("[jit_program_fuzz] model=680%02d backend=%s seeds=%llu..%llu len=%u raw=%u%% slices=%u budget=%lld\n",
                model, engine->backendName(),
                (unsigned long long)first, (unsigned long long)(first + seeds - 1),
                len, raw / 10, slices, budget);

    // One judged run of `p`: both cores from the same state to the same
    // random slice targets. Returns false with `why` on the first slice
    // whose states differ.
    moira::i64 c0 = 0, target = 0;
    uint64_t saves = 0;          // --savestate: round trips taken
    uint64_t overlayRaises = 0;  // --overlay: re-arms at slice boundaries
    uint64_t debts = 0;          // --debt: budgets set
    Totals retired;              // counters of engines replaced by --savestate
    long long fixedTarget = 0;   // --bisect: one slice to exactly c0 + this
    auto attempt = [&](const Program& p, uint64_t s, std::string& why) {
        load(*ref, m, p, uint32_t(s));
        load(*nat, m, p, uint32_t(s));
        // The two images are equal here (load writes the same bytes over
        // zeroes): the first slice's compare starts from them. The seed-end
        // whole compare below holds this to account too.
        if (ref->mem.tracked()) closeImages(*ref, *nat);
        engine->flushAll();               // new bytes under any old block
        if (watchJit) {
            nat->watchLo = p.base;
            nat->watchHi = p.base + 2 * uint32_t(p.code.size());
        }
        if (const char* w = std::getenv("FUZZ_WATCH")) {   // "lo,hi" hex, both cores
            char* end = nullptr;
            const uint32_t lo = uint32_t(std::strtoul(w, &end, 16));
            const uint32_t hi = uint32_t(std::strtoul(end + 1, nullptr, 16));
            ref->watchLo = nat->watchLo = lo;
            ref->watchHi = nat->watchHi = hi;
        }
        c0 = ref->getClock();
        nat->setClock(c0);
        Rng debtR{s * 0xBF58476D1CE4E5B9ull + 13};
        auto debt = [&] {
            const int acc = 1 - int(debtR.below(456)), stalled = int(debtR.below(4));
            ref->setDebt(acc, stalled);
            nat->setDebt(acc, stalled);
            debts++;
        };
        if (gDebt) debt();
        Rng r{s ^ 0xC0FFEEull};
        bool ok = true;
        target = c0;
        // --irq: the IPL pins change only at slice boundaries, identically
        // on both cores; an asserted level is held for a short slice and
        // then dropped, so the autovector handler (count, RTE) runs a few
        // times and the program goes on.
        Rng irqR{s * 0x5851F42D4C957F2Dull + 3};
        Rng traceR{s * 0xDA942042E4DD58B5ull + 5};
        Rng tcR{s * 0x9E3779B97F4A7C15ull + 7};
        Rng ovR{s * 0xD1B54A32D192ED03ull + 11};
        bool asserted = false;
        for (uint32_t k = 0; k < slices && ok; k++) {
            target += asserted ? 20 + (long long)irqR.below(400)
                               : 1 + (long long)r.below(uint32_t(2 * budget / slices));
            if (fixedTarget > 0) { if (k) break; target = c0 + fixedTarget; }
            if (gIrqTimed && ref->assertAt == INT64_MAX && ref->dropAt == INT64_MAX &&
                irqR.chance(700)) {
                const moira::i64 now = ref->getClock();
                const moira::i64 at = now + 1 + irqR.below(3000);
                const moira::i64 drop = at + 1 + irqR.below(600);
                auto level = moira::u8(1 + irqR.below(7));
                // Level 7 included on every model: a held level 7 used to
                // wedge the 68020 interpreter (seed 3, --model 20) until
                // Moira made it transition sensitive (Moira.h, nmiLatch).
                ref->arm(at, drop, level);
                nat->arm(at, drop, level);
            }
            try {
                ref->executeUntil(target);
                engine->executeUntil(target);
            } catch (const std::exception& e) {
                why = std::string("threw: ") + e.what();
                return false;
            }
            ok = same(*ref, *nat, why);
            if (ok && !jit::EngineGuardIndexProbe::liveCovers(*engine)) {
                why = "CodeGuard::live false while a slice is marked";
                ok = false;
            }
            if (ok && gSave && irqR.chance(400)) {
                // --savestate: the translated side continues on a FRESH core
                // and engine loaded from its own save state (the visitor the
                // product uses, Moira::pomVisitState). The host keeps RAM,
                // the models and the code guard, as the save-state contract
                // says; anything the visitor forgets diverges from here on.
                std::vector<uint8_t> blob;
                sav::Writer w(blob);
                nat->pomVisitState(w);
                // The image itself changes hands: the same bytes at the same
                // host address, with the record of its written pages.
                auto fresh = std::make_unique<FuzzCpu>(false);
                fresh->mem = std::move(nat->mem);
                fresh->portReads = nat->portReads;
                fresh->overlayUp = nat->overlayUp;
                fresh->overlayLatch = nat->overlayLatch;
                fresh->overlayDowns = nat->overlayDowns;
                fresh->overlayNowMoves = nat->overlayNowMoves;
                fresh->overlaySpans = nat->overlaySpans;
                fresh->splitSpans = nat->splitSpans;
                fresh->pomDirectFullExt = nat->pomDirectFullExt;   // --fullext's proof counters
                fresh->pomDirectFullIndirect = nat->pomDirectFullIndirect;
                fresh->setModel(m);
                fresh->setFPUModel(fpuModelFor(m));
                sav::Reader rd(blob.data(), blob.size());
                fresh->pomVisitState(rd);
                if (!rd.ok()) {
                    nat->mem = std::move(fresh->mem);
                    why = "save state did not read back";
                    return false;
                }
                fresh->assertAt = nat->assertAt;
                fresh->dropAt = nat->dropAt;
                fresh->tickAt = nat->tickAt;
                fresh->deadline = nat->deadline;
                fresh->evLevel = nat->evLevel;
                fresh->interrupts = nat->interrupts;
                fresh->watchLo = nat->watchLo;
                fresh->watchHi = nat->watchHi;
                fresh->logTag = nat->logTag;
                fresh->onCacr = nat->onCacr;
                retired.add(*engine);
                fresh->setFetchWindow(config.fetchWindow);
                fresh->fetchSpans = nat->fetchSpans;
                fresh->crossSpans = nat->crossSpans;
                auto freshEngine = makeEngine(*fresh);
                engine = std::move(freshEngine);   // the old engine still sees the old core
                nat = std::move(fresh);
                gEngine = engine.get();
                gNat = nat.get();
                saves++;
                if (std::getenv("FUZZ_LOG_DESC")) {
                    const auto rd32 = [&](uint32_t a) {
                        const auto& mm = nat->mem;
                        return uint32_t(mm[a]) << 24 | uint32_t(mm[a + 1]) << 16 | uint32_t(mm[a + 2]) << 8 | mm[a + 3];
                    };
                    std::printf("    desc root=%08X ptr[1]=%08X page[1][0]=%08X\n", rd32(0x800000),
                                rd32(0x800204), rd32(0x801100));
                }
                if (std::getenv("FUZZ_LOG_SLICES"))
                    std::printf("    [slice %u] save-state round trip at +%lld pc=%08X\n", k,
                                (long long)(nat->getClock() - c0), nat->getPC0());
            }
            if (std::getenv("FUZZ_LOG_SLICES"))
                std::printf("    [slice %u] end +%lld pc=%08X A0=%08X A3=%08X ipl-at=%lld drop=%lld\n", k,
                            (long long)(target - c0), ref->getPC0(), ref->getA(0), ref->getA(3),
                            ref->assertAt == INT64_MAX ? -1LL : (long long)(ref->assertAt - c0),
                            ref->dropAt == INT64_MAX ? -1LL : (long long)(ref->dropAt - c0));
            // --tracebit: T1 or T0 rises at a slice boundary, identically on both
            // cores, wherever the program happens to be (a block's middle
            // on the translated side).
            if (ok && gTraceBit && traceR.chance(350)) {
                // From the 68020 up, T0 (trace on change of flow) half of
                // the time: branches, jumps, returns, SR writes and, on
                // the 68040, the instructions that synchronize its pipe.
                // --t0only: T0 at every such boundary.
                const moira::u16 bit = gModel != 0 && (traceR.chance(500) || gT0Only) ? 0x4000 : 0x8000;
                ref->setSR(moira::u16((ref->getSR() & 0x3FFF) | bit));
                nat->setSR(moira::u16((nat->getSR() & 0x3FFF) | bit));
            }
            // --tcflip (68040): the page size flips (TC bit 14, 4 <-> 8 KB) at
            // a slice boundary, identically on both cores, without PFLUSH, so
            // translations made for the other page size are still in the
            // ATCs. [B] MC68040UM-1993 3.1.1: the ATC is not flushed by a TC
            // write. Whatever the tables then answer, both cores must agree;
            // a cache of a translation that ignores TC (direct040's probe
            // memo, CHANGELOG 2026-12-10 (sixth)) does not.
            if (ok && gTcFlip && gModel == 40 && tcR.chance(300)) {
                const moira::u16 tc = moira::u16(ref->getTC040() ^ 0x4000);
                ref->setTC040(tc);
                nat->setTC040(tc);
            }
            // ...and DTT0 turns on and off over the whole 16 MB, user and
            // supervisor alike (base 0, mask 0, E, S = 1x: MC68040UM 3.1.3):
            // a cache of a transparent-translation verdict (direct040's TT
            // memo) must see it.
            if (ok && gTcFlip && gModel == 40 && tcR.chance(300)) {
                const moira::u32 dtt = ref->getDTT0() ? 0 : 0xC000;
                ref->setDTT0(dtt);
                nat->setDTT0(dtt);
            }
            // --overlay: a latched removal, or the warm restart's re-arm,
            // identically on both cores, under whatever the translated side
            // has proved about the page.
            if (ok && gOverlay && ref->overlayLatch) {
                ref->lowerOverlay();
                nat->lowerOverlay();
            } else if (ok && gOverlay && !ref->overlayUp && ovR.chance(500)) {
                ref->raiseOverlay();
                nat->raiseOverlay();
                overlayRaises++;
            }
            if (ok && gDebt && debtR.chance(300)) debt();
            if (ok && gIrq && !gIrqTimed) {
                uint8_t level = 0;
                if (!asserted && irqR.chance(500)) level = uint8_t(1 + irqR.below(7));
                asserted = level != 0;
                ref->setIPL(level);
                nat->setIPL(level);
            }
            if (!ok) {
                char at[64];
                std::snprintf(at, sizeof at, " (slice %u, target +%lld)", k, (long long)(target - c0));
                why += at;
            }
        }
        // The program's end: the whole images, which the slices compared
        // only where written. A difference here is a write GuestRam did
        // not record, a harness fault, not a translator's.
        if (size_t i = 0; ok && ref->mem.tracked() && !sameRam(*ref, *nat, i, true)) {
            char buf[160];
            std::snprintf(buf, sizeof buf, "RAM byte interp $%llX jit $%llX at the program's end, "
                          "in no page reported written (harness: the RAM compare missed it)",
                          (unsigned long long)i, (unsigned long long)ref->mem[i] << 8 | nat->mem[i]);
            why = buf;
            return false;
        }
        return ok;
    };

    uint64_t failures = 0;
    std::vector<uint8_t> refMemAtFail, jitMemAtFail;
    std::vector<uint64_t> order;
    for (uint64_t s = first; s < first + seeds; s++) order.push_back(s);
    order.insert(order.end(), extra.begin(), extra.end());
    for (const uint64_t s : order) {
        Program p = build(s, len, raw);
        if (progress) std::fprintf(stderr, "seed %llu\n", (unsigned long long)s);
        std::string why;
        bool ok = attempt(p, s, why);
        if (!ok && shrink) {
            // Replace whole body instructions by NOPs, first to last, as
            // long as SOME divergence remains; repeat until a pass changes
            // nothing. Boundaries come from the disassembler on the
            // original bytes.
            load(*ref, m, p, uint32_t(s));
            std::vector<std::pair<uint32_t, uint32_t>> insns;   // word index, words
            char line[128];
            for (uint32_t w = kBodyWord; w < p.bodyEnd;) {
                const int n = ref->disassemble(line, p.base + 2 * w);
                const uint32_t words = uint32_t(n > 0 ? n : 2) / 2;
                insns.push_back({w, words});
                w += words;
            }
            for (bool progress = true; progress;) {
                progress = false;
                for (const auto& [w, words] : insns) {
                    bool allNop = true;
                    for (uint32_t k = 0; k < words && w + k < p.code.size(); k++)
                        allNop &= p.code[w + k] == 0x4E71;
                    if (allNop) continue;
                    Program q = p;
                    for (uint32_t k = 0; k < words && w + k < q.code.size(); k++) q.code[w + k] = 0x4E71;
                    std::string why2;
                    if (!attempt(q, s, why2)) { p = q; why = why2; progress = true; }
                }
            }
            attempt(p, s, why);
            std::printf("  shrunk seed=%llu to %zu live instruction(s)\n", (unsigned long long)s,
                        size_t(std::count_if(insns.begin(), insns.end(), [&](auto in) {
                            return p.code[in.first] != 0x4E71; })));
            // The live instructions, as the reference disassembles them
            load(*ref, m, p, uint32_t(s));
            for (const auto& [w, words] : insns) {
                if (p.code[w] == 0x4E71) continue;
                ref->disassemble(line, p.base + 2 * w);
                std::printf("    $%06X  %s\n", p.base + 2 * w, line);
            }
        }
        if (!ok && bisect) {
            // Smallest single-slice target that still diverges: the JIT
            // then stops right after the first wrong boundary.
            long long lo = 0, hi = (long long)(target - c0);
            while (lo + 1 < hi) {
                const long long mid = (lo + hi) / 2;
                fixedTarget = mid;
                std::string w;
                if (attempt(p, s, w)) lo = mid; else hi = mid;
            }
            fixedTarget = hi;
            ok = attempt(p, s, why);
            std::printf("  bisect seed=%llu: first diverging single-slice target +%lld\n",
                        (unsigned long long)s, hi);
            fixedTarget = 0;
            if (ok) { std::printf("  (bisect lost the failure)\n"); ok = false; }
            else { fixedTarget = hi; }
        }
        if (!ok) {
            refMemAtFail.assign(ref->mem.begin(), ref->mem.end());
            jitMemAtFail.assign(nat->mem.begin(), nat->mem.end());
            failures++;
            std::printf("  FAIL seed=%llu laps=%u words=%zu: %s\n", (unsigned long long)s,
                        p.laps, p.code.size(), why.c_str());
            if (verbose) {
                // Listing, then the interpreter's own trace up to the
                // failing slice (bounded): the first instruction whose
                // effect differs is usually visible against the JIT's state.
                load(*ref, m, p, uint32_t(s));
                char line[128];
                for (uint32_t a = p.base; a < p.base + 2 * p.code.size();) {
                    const int n = ref->disassemble(line, a);
                    std::printf("    %06X  %s\n", a, line);
                    a += uint32_t(n > 0 ? n : 2);
                }
                ref->setClock(c0);
                ref->watchLo = p.base;
                ref->watchHi = p.base + 2 * uint32_t(p.code.size());
                unsigned shown = 0;
                while (ref->getClock() < target && shown < 4000) {
                    const uint32_t pc = ref->getPC0();
                    ref->disassemble(line, pc);
                    const moira::i64 before = ref->getClock();
                    ref->execute();
                    if (shown++ < 4000 && traceAll)
                        std::printf("    t %06X +%-6lld %-40s D0=%08X D1=%08X D3=%08X SR=%04X\n", pc,
                                    (long long)(before - c0), line, ref->getD(0), ref->getD(1), ref->getD(3),
                                    ref->getSR());
                }
                ref->watchHi = 0;
                unsigned count = 0, head = 0;
                const auto* ev = engine->dispatchRing(count, head);
                const unsigned n = count < 24 ? count : 24;
                if (!n) std::printf("    (no dispatch ring: set POM68K_JIT_DISPATCH_RING=1)\n");
                for (unsigned k = n; k > 0; k--) {
                    const auto& e = ev[(head + jit::Engine::kDispatchRing - k) % jit::Engine::kDispatchRing];
                    std::printf("    ring pc=%08X clock=+%lld target=+%lld kind=%u exit=%u instrs=%u\n",
                                e.pc, (long long)(e.clock - c0), (long long)(e.target - c0),
                                e.kind, e.exit, e.instrs);
                }
                {
                    unsigned shownDiff = 0;
                    for (size_t i = 0; i < nat->mem.size() && shownDiff < 16; i++)
                        if (jitMemAtFail[i] != refMemAtFail[i]) {
                            std::printf("    ram $%06zX interp $%02X jit $%02X\n", i, refMemAtFail[i], jitMemAtFail[i]);
                            shownDiff++;
                        }
                }
                std::printf("    jit final: PC=%08X clock=+%lld SR=%04X\n", nat->getPC0(),
                            (long long)(nat->getClock() - c0), nat->getSR());
            }
            if (failures >= 20) { std::printf("  (stopping after 20 failures)\n"); break; }
        } else if (verbose) {
            std::printf("  ok seed=%llu pc=%08X clock=+%lld\n", (unsigned long long)s,
                        ref->getPC0(), (long long)(ref->getClock() - c0));
            if (traceAll) {
                // The first instructions of a passing seed, for runs that
                // look wrong without diverging (cycle cost, exception storms).
                load(*ref, m, p, uint32_t(s));
                ref->setClock(c0);
                char line[128];
                // TRACE_FROM (hex pc): start printing at the first visit.
                const char* from = std::getenv("FUZZ_TRACE_FROM");
                const uint32_t fromPc = from ? uint32_t(std::strtoul(from, nullptr, 16)) : 0;
                bool on = !from;
                int printed = 0;
                for (int i = 0; i < 2000000 && printed < 120 && ref->getClock() < target; i++) {
                    const uint32_t pc = ref->getPC0();
                    if (!on && pc == fromPc) on = true;
                    const moira::i64 before = ref->getClock();
                    if (on) ref->disassemble(line, pc);
                    ref->execute();
                    if (on) {
                        std::printf("    t %06X +%-6lld %-36s SR=%04X CACR=%08X\n", pc,
                                    (long long)(before - c0), line, ref->getSR(), ref->getCACR());
                        printed++;
                    }
                }
            }
        }
    }
    if (gAudit.on)
        std::fprintf(stderr, "[jit_program_fuzz] audit: %llu page change(s), every one recorded\n",
                     (unsigned long long)gAudit.changed);
    Totals st = retired;
    st.add(*engine);
    const unsigned long long native = st.instrs - st.slowInstrs - st.windowInstrs - st.traceInstrs;
    if (stats) {
        std::printf("[jit_program_fuzz] exceptions by vector (interpreter):");
        for (int v = 0; v < 256; v++)
            if (ref->jumps[v]) std::printf(" %d:%llu", v, (unsigned long long)ref->jumps[v]);
        std::printf("\n");
    }
    if (stats && gMmu) {
        // Descriptor U bits the last program's walks set: proof translation ran.
        unsigned used = 0;
        for (uint32_t a = 0x00800000; a < 0x00806000; a += 4) used += (ref->mem[a + 3] & 0x08) != 0;
        std::printf("[jit_program_fuzz] descriptors with U set (last program): %u\n", used);
    }
    if (gSave) std::printf("[jit_program_fuzz] save-state round trips: %llu\n",
                           (unsigned long long)saves);
    if (gIrq) std::printf("[jit_program_fuzz] interrupts taken: interpreter %llu, translator side %llu\n",
                          (unsigned long long)ref->interrupts, (unsigned long long)nat->interrupts);
    std::printf("[jit_program_fuzz] %s: %llu failure(s); blocks compiled=%llu run=%llu instrs=%llu native=%llu slow=%llu\n",
                failures ? "FAIL" : "OK", (unsigned long long)failures,
                (unsigned long long)st.blocksCompiled, (unsigned long long)st.blocksRun,
                (unsigned long long)st.instrs, native, (unsigned long long)st.slowInstrs);
    // The 68040 fetch window (queue patch 19) and the 68030 cache fills'
    // page table (queue patch 25) must have opened on the translated side
    // and never on the reference.
    if (family == jit::kGuest68040 || family == jit::kGuest68030) {
        std::printf("[jit_program_fuzz] fetch spans: reference %llu, translated side %llu\n",
                    (unsigned long long)ref->fetchSpans, (unsigned long long)nat->fetchSpans);
        if (ref->fetchSpans != 0 || config.fetchWindow != (nat->fetchSpans > 0)) {
            std::printf("[jit_program_fuzz] FAIL: the fetch window did not run as configured\n");
            return 1;
        }
    }
    // --pagecross proves something only if the code's second page was
    // fetched through its own window.
    if (gPageCross) {
        std::printf("[jit_program_fuzz] pagecross: windows opened on the remapped page %llu\n",
                    (unsigned long long)nat->crossSpans);
        if (nat->crossSpans == 0) {
            std::printf("[jit_program_fuzz] FAIL: the remapped page was never fetched\n");
            return 1;
        }
    }
    // --overlay proves something only if the overlay moved both ways and
    // the translated side was handed the covered page as RAM.
    if (gOverlay) {
        std::printf("[jit_program_fuzz] overlay: taken down %llu time(s), raised %llu, "
                    "covered page served as RAM %llu time(s)\n",
                    (unsigned long long)ref->overlayDowns, (unsigned long long)overlayRaises,
                    (unsigned long long)nat->overlaySpans);
        if (ref->overlayDowns == 0 || overlayRaises == 0 || nat->overlaySpans == 0) {
            std::printf("[jit_program_fuzz] FAIL: the overlay never moved, or never reached the probe\n");
            return 1;
        }
        if (gOverlayNow) {
            std::printf("[jit_program_fuzz] overlay moves made inside an access: %llu\n",
                        (unsigned long long)ref->overlayNowMoves);
            if (ref->overlayNowMoves == 0) {
                std::printf("[jit_program_fuzz] FAIL: no access moved the overlay\n");
                return 1;
            }
        }
    }
    // --splitpage proves something only if the window was read and the
    // translated side was given the page's RAM, in spans the page splits
    if (gSplitPage) {
        std::printf("[jit_program_fuzz] splitpage: window reads %llu, spans given in the page %llu\n",
                    (unsigned long long)ref->splitReads, (unsigned long long)nat->splitSpans);
        if (ref->splitReads == 0 || nat->splitSpans == 0) {
            std::printf("[jit_program_fuzz] FAIL: the split page was never read through its window, or never given in a span\n");
            return 1;
        }
    }
    // --debt proves something only if the backend it judges took the
    // stalled charge: native040 and native030 in a run, direct040 in its step (the
    // counters live on the core: a --savestate run keeps only the last core's)
    if (gDebt) {
        const std::string be = engine->backendName();
        std::printf("[jit_program_fuzz] debt: budgets set %llu, stalled charges: direct steps %llu, native runs %llu\n",
                    (unsigned long long)debts, (unsigned long long)nat->pomDirectStalls,
                    (unsigned long long)nat->pomNativeStalls);
        if (debts == 0 || (testjit::compilesRuns(be) && nat->pomNativeStalls == 0) ||
            (be == "direct040" && nat->pomDirectStalls == 0)) {
            std::printf("[jit_program_fuzz] FAIL: the %s backend never took the stalled charge\n", be.c_str());
            return 1;
        }
    }
    // --fullext proves something only if direct040 formed full-format
    // operands itself (native040 refuses them and steps through it)
    if (gFullExt) {
        const std::string be = engine->backendName();
        std::printf("[jit_program_fuzz] fullext: full-format operands formed by direct040 %llu, "
                    "of which memory-indirect JSR %llu\n",
                    (unsigned long long)nat->pomDirectFullExt, (unsigned long long)nat->pomDirectFullIndirect);
        if ((be == "native040" || be == "direct040") &&
            (nat->pomDirectFullExt == 0 || (gExt && nat->pomDirectFullIndirect == 0))) {
            std::printf("[jit_program_fuzz] FAIL: the %s backend never formed a full-format operand%s\n",
                        be.c_str(), gExt ? " (or no memory-indirect JSR under --ext)" : "");
            return 1;
        }
    }
    // --codebytes proves something only if the buffer was found full and
    // dropped, and (x86-64) the shared prologue and tails placed again after
    if (gCodeBytes) {
        const auto cc = jit::EngineGuardIndexProbe::backend(*engine)->codeCounters();
        std::printf("[jit_program_fuzz] codebytes %zu: drops %llu, commons %llu (after a drop %llu), "
                    "run bytes %llu, largest run %llu\n", gCodeBytes,
                    (unsigned long long)cc.drops, (unsigned long long)cc.commons,
                    (unsigned long long)cc.commonsAfterDrop, (unsigned long long)cc.bytes,
                    (unsigned long long)cc.largest);
#if defined(__x86_64__)
        const bool commonsAgain = cc.commonsAfterDrop > 0;
#else
        const bool commonsAgain = true;   // no code shared between runs (JitBackendNative040A64.inl)
#endif
        if (cc.drops == 0 || !commonsAgain) {
            std::printf("[jit_program_fuzz] FAIL: the %s backend never dropped a full buffer%s\n",
                        engine->backendName(), cc.drops ? ", or never placed its shared code again" : "");
            return 1;
        }
    }
    // --icache proves something only if programs started with the cache on
    if (gIcache) {
        std::printf("[jit_program_fuzz] icache: %llu program loads with the cache on and not frozen\n",
                    (unsigned long long)gIcacheOn);
        if (gIcacheOn == 0) {
            std::printf("[jit_program_fuzz] FAIL: no program started with the instruction cache on\n");
            return 1;
        }
    }
    // A backend that compiles runs and executed none was not judged
    if (testjit::compilesRuns(engine->backendName()) && native == 0) {
        std::printf("[jit_program_fuzz] FAIL: the %s backend executed no instruction itself\n",
                    engine->backendName());
        return 1;
    }
    // POM68K_JIT_REQUIRE_NATIVE (the jit-fast contract, as in
    // SstJitLockstep.h): on a native host a run that compiled nothing
    // proves only the interpreter against itself.
    if (std::getenv("POM68K_JIT_REQUIRE_NATIVE") &&
        (!engine->nativeBackend() || native == 0)) {
        std::printf("[jit_program_fuzz] FAIL: no native code ran (backend %s)\n",
                    engine->backendName());
        return 1;
    }
    return failures ? 1 : 0;
}
