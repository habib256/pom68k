Title: 68040: a faulted MOVEM write restarts the instruction

Status: DRAFT, not posted. The owner reads the exact text before anything is
sent (queue patch 21, `0021-68040-a-faulted-MOVEM-write-restarts-the-instruction.patch`).

Body:

#61 keeps a write that the MMU rejects on a 68040 in a write-back buffer and lets the instruction run to its end. MOVEM is the one instruction for which the manual describes a different continuation:

- MC68040UM §8.4.6.2: "CM is set if a data access encounters a bus error for a MOVEM. Since the MOVEM operation can write over the memory location or registers used to calculate the effective address, the M68040 internally saves the effective address after calculation. When MOVEM encounters a bus error, a stack frame is created with CM set, and the effective address field contains the calculated effective address for the instruction. When RTE is executed, MOVEM restarts using the effective address on the stack (instead of repeating the effective address calculate operation) if the address mode is PC relative (mode = 111, register = 010 or 011) or indirect with index (mode = 110)."
- MC68040UM §8.4.6.7: "If the MOVEM continuation bit is set, the processor restores the calculated effective address from the stack frame, increments the active supervisor stack pointer by 30 words, and restarts the MOVEM instruction at a point after the effective address calculation. All operand accesses for the MOVEM that occurred before the faulted access are repeated."

So a MOVEM whose write faults is not completed with write-backs. It is restarted, and the accesses that went through before the fault are made again. Today `MOVEM.L D0-D1,(A0)` to a write-protected page ends with both writes in write-back 2 and 3 and the PC of the next instruction.

The change:

- `execMovemRgEa()` sets a new flag `movemCycle` while it runs (an RAII guard, like `rmwCycle`).
- `holdWriteBack()` returns false while the flag is set, so the instruction is aborted and restarted as before #61: the frame holds the address of the MOVEM, and RTE executes it again.
- The flag is cleared by `clearState()` and `reset()`. It is never set at an instruction boundary, so no state is added.

Not modeled: the CM bit and the saved effective address. RTE recomputes the address. That gives the same value, because MOVEM to memory changes no register before it completes (a predecrement is undone when the instruction is aborted).

Tests (MmuExecTests.cpp, "A faulted write does not restart the instruction (68040)"):

- "Two faulted writes" and "Three faulted writes" use MOVEM. Move them to MOVEP.L, which writes four bytes: two failed bytes are kept, and a third aborts the instruction.
- A new subcase "MOVEM restarts": `MOVEM.L D0-D1,(A0)` to a protected page stacks the address of the MOVEM, no write-back is pending, and after the handler unprotects the page and returns, both long words are stored.

TO DO before posting (none done yet):

- [ ] Branch on Dirk's current master with the change and the test changes above; his Unit suite in Release and Debug.
- [ ] Re-read §8.4.6.2/§8.4.6.7 against the frame the change stacks (FA, SSW of the first faulted write).
- [ ] Owner reads this text.
