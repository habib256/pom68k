Title: 68030: the transparent translation registers work without the E bit

Body:

On the 68030, `Moira::translate()` returns before the MMU is asked when the E bit of TC is clear (`if (!mmu.isEnabled()) return addr;`, `MoiraExecMMU_cpp.h`). The TT0 and TT1 registers are therefore ignored as long as translation is disabled. The manual says they are not:

- MC68030UM (second edition) §9.7.3: "The TTx registers operate independently of the E bit in the TC register and the state of the MMUDIS signal."
- §9.7.2, E bit of TC: "When translation is disabled, logical addresses are used as physical addresses. [...] The state of the E bit does not affect the use of the transparent translation registers."
- §9.2.3: "Note that the assertion of MMUDIS does not affect the operation of the transparent translation registers."

A transparently translated address is used unchanged, "without modification, and without protection checking" (§9.7.3), and "The MMU does not explicitly check write protection for the addresses in these blocks" (§9.3). So the address of an access is the same with or without the TT registers when E is clear. What is lost is the CI bit: "When this bit is set, the contents of a matching address are not stored in the internal instruction or data cache" (§9.7.3, Cache Inhibit). Today, a program that enables a TT register with CI set and leaves E clear gets its data cached.

The change:

- `MMU030::hasTT()` tells whether the E bit of TT0 or TT1 is set.
- `MMU::isActive()` is true on the 68030 if TC.E or the E bit of a TT register is set, and equals `isEnabled()` on the 68040. `Moira::translate()` calls the MMU when `isActive()` is true.
- `MMU030::translate()` checks the TT registers first, as before. If none matches and TC.E is clear, it returns the address unchanged, without looking at the ATC.
- `isEnabled()` keeps its meaning, so the `State::MMU` flag, `didEnableMMU()`/`didDisableMMU()`, `peek()` and the pipe stages of the bus fault frame are unchanged. A TT match can't fault, so none of these is affected.
- The 68040 is unchanged.

Test (in `MmuExecTests.cpp`, new test case "Transparent translation without the E bit (68030)"):
- TC.E clear, ED set, TT0 matches everything with RWM set. Two `MOVE.L (A0),D0`: with CI clear, the second read is a cache hit (4 bus reads through the 16-bit port). With CI set, both reads go to the bus (8).
- TC.E clear, tables set up that would map logical $2000 to $5000, and an enabled TT0 that doesn't match. `MOVE.L (A0),D0` reads logical $2004 unchanged and takes no exception. This checks that an access that misses the TT registers doesn't reach the ATC or the tables.

On `5011f37` the first part fails (8 expected, 4 read). The second part passes there and fails if the `isEnabled()` check in `MMU030::translate()` is removed. With the change, all 8 assertions pass.

What was run: `ctest -LE dasm` passes on this commit (25/25), including Unit (186 test cases, 6449 assertions) and RetryMoira030 (100 %).

Not covered:
- No hardware capture. The evidence is the manual.
- CPU space: with TC.E clear and a TT register enabled, a CPU space access now goes through `MMU030::translate()`, which returns `ci = true` for FC 7. That's what it already does with TC.E set, and the manual agrees: "The data cache stores data references to any address space except CPU space (FC = $7)" (§6.1.2).
- MMUDIS has no input in Moira, so the second half of the §9.7.3 sentence has nothing to apply to.
- The 68040 transparent translation registers are not part of this change. I haven't checked what the 68040 manual says about them with E clear.
