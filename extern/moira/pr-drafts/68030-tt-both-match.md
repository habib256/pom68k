Title: 68030: the CI bits of two matching TT registers are ORed

Body:

The blocks of TT0 and TT1 may overlap: "the two blocks can overlap, or they can be separate" (MC68030UM, second edition, §9.3). For an access that both registers match, the manual says how their cache inhibit bits combine:

- §9.3: "For an access, if either of these registers match, the access is transparently translated. If both registers match, the CI bits are ORed together to generate the CIOUT signal."
- §9.3: "CIOUT is used by the on-chip instruction and data caches to inhibit cacheing of data associated with this address."
- §9.2.1, step 2: "use the logical address as a physical address for the memory access when one or both of the registers match."

`MMU030::translate()` returns at the first match and takes that register's CI bit only. If TT0 matches with CI clear and TT1 matches with CI set, the access is cached, although TT1 inhibits caching for its block.

The change: `MMU030::translate()` checks both registers. The access is transparent if either one matches, and it's cache inhibited if a matching register has CI set. The read-modify-write rule from #58 is unchanged: a register with RWM clear is skipped for both cycles of a read-modify-write operation.

Write protection doesn't need the same treatment. The 68030 TT registers have no write-protect bit (Figure 9-37 lists E, CI, R/W, RWM, FC BASE, FC MASK and the two address fields), and "The MMU does not explicitly check write protection for the addresses in these blocks" (§9.3). Both registers already lead to the same address, so CI is the only attribute that two matches can disagree on.

Test (in `MmuExecTests.cpp`, new test case "Both transparent translation registers match (68030)"): TC.E set, ED set, TT0 and TT1 both match everything with RWM set. Bits 0 and 1 of a loop counter set the CI bits of TT0 and TT1. Two `MOVE.L (A0),D0`: without CI, the second read is a cache hit (4 bus reads through the 16-bit port). With CI set in TT0, in TT1 or in both, both reads go to the bus (8).

On `5011f37` the case "CI in TT1 only" fails (8 expected, 4 read). With the change, all 8 assertions pass.

What was run: `ctest -LE dasm` passes on this commit (25/25), including Unit (186 test cases, 6449 assertions) and RetryMoira030 (100 %).

Not covered:
- No hardware capture. The evidence is the manual.
- PTEST: §9.7.4 sets the T bit of MMUSR "if a match occurred in either (or both) of the transparent translation registers". `MMU030::test()` already ORs the two matches, so it's unchanged.
- The test uses TC.E set. With TC.E clear, Moira doesn't consult the TT registers today. That's a separate issue, and a separate pull request.
