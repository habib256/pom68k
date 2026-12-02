Title: 68030: instruction fetches are not read-modify-write cycles for the MMU

Body:

#58 made the MMU treat the cycles of CAS, CAS2 and TAS as writes. I got the scope wrong there. `Moira::translate()` passes `rmwCycle` to `mmu.translate()` for every access, and since #56 `rmwCycle` is set from the start of these instructions to their end (`RmwGuard` in `execCas`, `execCas2` and `execTasEa`). The extension words and the prefetch that ends the instruction are translated as writes, too. As a result, on master:

- The page holding the code is marked modified by every TAS, CAS or CAS2 executed from it.
- A TAS, CAS or CAS2 executed from a write-protected page takes a bus error on its own instruction fetch. With the code page write protected, `CAS.L D1,D2,(A0)` takes a bus error on its own extension word and never reaches its operand.
- From reading the code (not covered by a test): with a transparent translation register that matches program space and has RWM clear, these fetches leave transparent translation and go through the tables.

What the manual says (MC68030UM, second edition):

- §7.1.1: "The read-modify-write cycle signal (RMC) is asserted at the beginning of the first bus cycle of a read-modify-write operation, and remains asserted until completion of the final bus cycle of the operation."
- §7.3.3 and Figure 7-29: the processor locks the bus, runs the read cycle and the write cycle(s) of the operand, unlocks the bus ("NEGATE RMC") and only then starts the next cycle. "The test and set (TAS) and compare and swap (CAS and CAS2) instructions are the only MC68030 instructions that utilize read-modify-write operations."
- §8.2.3: "the memory management unit of the MC68030 treats any bus cycle with RMC asserted as a write operation for protection checking regardless of the state of R/W signal."
- §9.5.1.1 (M bit): "An access is considered to be a write for updating purposes if either the R/W or RMC signal is low."

The two MMU rules apply to cycles with RMC asserted, and RMC covers the operand cycles only. The instruction words are fetched outside that sequence.

The change passes the read-modify-write mark to the MMU for data space only: `rmwCycle && !prog`, with `prog = (fc & 3) == 2`. This is the test that `completeBusError()` and the special status word of an MMU fault already use for RM. The `prog` variable moves up a few lines so that both uses share it. Nothing else changes. The memory-indirect pointer fetch is already excluded in `computeEAfull()`, and a bus error on one of these instruction fetches already reports RM clear.

I kept `RmwGuard` where it is. Narrowing it to the operand cycles would need changes in `readOp()`, which fetches the extension words of `(d16,An)` and the other modes while the guard is set. The function code tells the MMU the same thing at one place.

Tests (in `MmuExecTests.cpp`, test case "Read-modify-write cycles count as writes (68030)"):
- New subcase "Instruction fetches": `CAS.L D1,D2,(A0)` followed by `TAS 4(A0)`, executed from a writable code page and from a write-protected one. It checks that both instructions complete (PC0 behind TAS), that TAS has written its operand, that the operand page is marked modified, and that the code page is not.

On master the subcase fails 4 of its 8 assertions: the code page M bit on the writable page, and on the write-protected page the three checks that follow from the bus error on the extension word of CAS (PC0, the TAS operand, the operand page M bit). With the change, all pass.

What was run: `ctest -LE dasm` passes on this commit (25/25), including Unit, RetryMoira030 and RetryMoira040.

Not covered:
- No hardware capture. The evidence is the manual's description of the RMC signal and of the two MMU rules.
- The 68040 is unchanged: its MMU does not take the read-modify-write mark.
- Write protection is checked on the operand's read cycle, as #58 does. The fetches of the instruction that follows are ordinary reads.
