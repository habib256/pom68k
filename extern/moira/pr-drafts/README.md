# Pull-request drafts for Dirk Hoffmann's Moira

Texts of pull requests that are prepared but not opened. Each file is named
after its branch on the fork `habib256/Moira` (one commit on his `master`,
`35d79ce1` since 2026-11-28; first written on `bf98107f`). Nothing here is posted without the owner's approval of the
exact text.

| Draft | Branch | Commit | Queue patch |
|---|---|---|---|
| `6888x-fmove-out-mid-instruction.md` | `6888x-fmove-out-mid-instruction` | `557ae27` | 13 |
| `trace-frame-fault.md` | `trace-frame-fault` | `7f776c6` | 4 (trace half) |
| `reset-bus-fault.md` | `reset-bus-fault` | `f448640` | 4 (reset half) |
| `68030-rmw-instruction-fetch.md` | `68030-rmw-instruction-fetch` (local, not pushed; on `5011f37`) | `f6ea3b4` | 17 |
| `68030-cdis.md` | `68030-cdis` (local, not pushed; on `5011f37`) | `9814442` | 18 |
| `68030-tt-without-translation.md` | `68030-tt-without-translation` (local, not pushed; on `5011f37`) | `a239a79` | not in the queue |
| `68030-tt-both-match.md` | `68030-tt-both-match` (local, not pushed; on `5011f37`) | `4ef9f2f` | not in the queue |

Each was verified twice (the manuals; reproduction and code) and passes his
full `ctest` (26/26) on `bf98107f`; rebased on `c6fbb4ea` then `35d79ce1`, each passes
`ctest -LE dasm` (24/24, the set his CI runs for a pull request), and the
assertion counts quoted in the drafts are unchanged there. `trace-frame-fault`
and `reset-bus-fault` both append to `Tests/Unit/BusErrorTests.cpp`: the
second one merged needs a rebase that keeps both sets of tests. Fetch them with
`git fetch https://github.com/habib256/Moira.git <branch>`.
Delete a draft once its pull request is open and recorded in
`../patches/queue.tsv`.
