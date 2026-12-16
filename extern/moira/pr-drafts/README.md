# Pull-request drafts for Dirk Hoffmann's Moira

Texts of pull requests that are prepared but not opened. Each file is named
after its branch on the fork `habib256/Moira` (one commit on his `master`,
`5011f37` when they were last rebased, on 2026-12-03; his `master` is
`f6ff67f` since 2026-12-04; first written on `bf98107f`). The first three
were pushed on `35d79ce1`; their rebase on `5011f37` is local, not pushed yet. Nothing here is posted without the owner's approval of the
exact text.

| Draft | Branch | Commit | Queue patch |
|---|---|---|---|
| `6888x-fmove-out-mid-instruction.md` | `6888x-fmove-out-mid-instruction` | `ee5b2ea` (pushed: `557ae27`) | 13 |
| `trace-frame-fault.md` | `trace-frame-fault` | `0182f14` (pushed: `7f776c6`) | 4 (trace half) |
| `reset-bus-fault.md` | `reset-bus-fault` | `dd3c41e` (pushed: `f448640`) | 4 (reset half) |
| `68030-rmw-instruction-fetch.md` | `68030-rmw-instruction-fetch` (local; superseded on 2026-12-03 by PR #59, opened by the owner from the fork branch `68030-rmc-instruction-fetch`, `09e11c7`, merged on 2026-12-04) | `f6ea3b4` | none (upstream) |
| `68030-cdis.md` | `68030-cdis` (local, not pushed; on `5011f37`) | `9814442` | 16 |
| `68030-bus-termination.md` | `68030-bus-termination` (local, not pushed; on `5011f37`) | `70876fb` | 17 |
| `68030-tt-without-translation.md` | `68030-tt-without-translation` (local, never pushed; superseded by PR #65, opened from the fork branch `mc68030-tt-disabled`, `5fee18c`, merged on 2026-12-11) | `a239a79` | none (upstream) |
| `68030-tt-both-match.md` | `68030-tt-both-match` (local, not pushed; on `5011f37`) | `4ef9f2f` | 18 |

Each was verified twice (the manuals; reproduction and code) and passes his
full `ctest` (26/26) on `bf98107f`; rebased on `c6fbb4ea`, `35d79ce1` and
then `5011f37` (2026-12-03), each passes `ctest -LE dasm` (25/25 on
`5011f37`, the set his CI runs for a pull request, including the Musashi
facade built with `MOIRA_VIRTUAL_API=false`), and the failure counts on
master quoted in the drafts are unchanged there. `trace-frame-fault`
and `reset-bus-fault` both append to `Tests/Unit/BusErrorTests.cpp`: the
second one merged needs a rebase that keeps both sets of tests. Fetch them with
`git fetch https://github.com/habib256/Moira.git <branch>`.
`68030-bus-termination` was written on `5011f37`: `ctest -LE dasm` 25/25
there (its draft), and its manual quotes were read again in the locked
MC68030UM-1989 when it was vendored as queue patch 18 (2026-12-03).
`68030-tt-without-translation` and `68030-tt-both-match` were vendored
as queue patches 19 and 20 the same day, their `Moira/` changes identical
to the branches' (only the diff context differs, the queue being below
them), and their quotes read again in the locked MC68030UM-1989.
Delete a draft once its pull request is open and recorded in
`../patches/queue.tsv`.
