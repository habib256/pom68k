#!/usr/bin/env python3
"""Run a ctest tier detached from the session, and keep what it proved.

Why this exists
---------------
A machine tier (`-L 'm040|m030|etalon'`) runs for hours. On 2026-12-03 one
was launched from a shell script; the host was restarted five minutes later
and the tier died after three gates, leaving no end marker, nothing to say
so and nothing to continue from (`CHANGELOG.md` 2026-12-03). Three things
were missing, and this tool is those three things:

  * the run does not depend on the session that launched it (its own
    session id, reparented to init), and keeps the host awake on macOS;
  * every run has a directory that says what it was: commit, dirty flag,
    label, jobs, each ctest segment's console and per-gate log, an end
    record. A run with no end record and no live process is DEAD, and
    `status` says so instead of leaving a silent half log;
  * a dead or stopped run RESUMES: the gates with a complete block in the
    saved logs are kept, only the others run again, and the segments merge
    into one log that `status_md.py --record-run` and
    `gate_execution_census.py` read as one run.

It also holds the rule that two tiers must not share the writable media of
one source tree (`hdv/work/`, the scratch images at the root): a second
`start` is refused while a tier is alive, unless `--allow-concurrent` states
that the labels are disjoint.

    tools/run_tier.py start -L 'm040|m030|etalon' -j3
    tools/run_tier.py status            # latest run: progress, reds, ETA
    tools/run_tier.py resume            # after a death or a `stop`
    tools/run_tier.py record --note "full machine tier"   # -> STATUS.md
    tools/run_tier.py diff RUN_A RUN_B  # verdict changes and time drift
    tools/run_tier.py verdict RUN_A RUN_B   # the stability verdict
    tools/run_tier.py host              # is this host fit to time a tier?
    tools/run_tier.py list

Runs live in `<build-dir>/tier-runs/<stamp>-<commit>/`, inside the ignored
build tree: nothing here can be swept into a commit. A RUN argument is a
directory, or a unique substring of a run's name; the default is the latest.

`diff` is the stability instrument: two runs of the same tier on the same
tree must give the same verdict per gate, and a gate whose verdict or time
moves between them is named. `verdict` is its ruling: STABLE only when the
runs are finished, of one tree, one label and one environment, every gate of
the roster executed in each (a soft-skip proves nothing) and no verdict
moved.

What a run IS is recorded with it, because a run is only comparable to a run
of the same thing:

  * the tree: the commit and a fingerprint of the uncommitted changes to the
    build inputs. `+dirty` alone cannot tell two different dirty trees
    apart, and `resume` refuses when either moved;
  * the environment: `--env KEY=VALUE` reaches every gate and is part of the
    run's identity and of its recorded note. This is how the same tier runs
    under another engine (`--env POM68K_CPU_ENGINE=jit`): `diff` between the
    two runs is then the interpreter/JIT reading, verdict per gate and the
    median time ratio;
  * the host: load, memory, backup and indexing activity at each segment's
    start. A tier on a busy host keeps its verdicts and loses its times:
    the note says HOST BUSY, by the bar of `tests/BenchHarness.h` (1-minute
    load over a quarter of the hardware threads);
  * the baseline: each gate's time in the latest earlier run of this build
    tree under the same environment, so that `status` can name a gate
    running far slower than last time while there is still time to look.
    Not ctest's cost file: that is a mean over every run the build tree ever
    saw, and on 2026-12-03 it still averaged the fork's JIT era — a 68040
    boot read x6.4 "slow" against it and was merely interpreted.
"""

import argparse
import datetime
import glob
import hashlib
import json
import os
import platform
import re
import shutil
import signal
import statistics
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gate_execution_census import census  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOCK = os.path.join(ROOT, "run", "tier.lock")

# ctest's console line for a finished gate:
#   " 12/92 Test  #40: docs_test .........   Passed    0.52 sec"
#   "  3/92 Test   #7: foo_etalon ........***Failed   12.00 sec"
#   "374/500 Test #453: jit_x_test ...***Not Run (Disabled)   0.00 sec"
#   "  1/5 Test   #1: dir2hfs_selftest ...***Skipped   0.01 sec"
DONE = re.compile(
    r"^\s*(\d+)/(\d+) Test\s+#(\d+): (\S+) \.*\s*"
    r"(Passed|\*\*\*[A-Za-z ]+?(?:: ?\S+)?(?: \([A-Za-z ]+\))?)"
    r"\s+([\d.]+) sec", re.M)
STARTED = re.compile(r"^\s*Start\s+(\d+): (\S+)$", re.M)
# `ctest -N` lists a DISABLED gate as "  Test #453: name (Disabled)"; it is
# selected by the label, ctest reports it, so it belongs to the roster.
LISTED = re.compile(r"^\s*Test\s+#(\d+): (\S+)(?: \(Disabled\))?$", re.M)
# The console verdict of a DISABLED gate: not run, and not a red either.
DISABLED = "Not Run (Disabled)"
# The console verdict of a gate ctest itself skipped (its SKIP_RETURN_CODE,
# or its SKIP_REGULAR_EXPRESSION): green, and never counted executed.
SKIPPED = "Skipped"
NOT_RED = ("Passed", DISABLED, SKIPPED)
BLOCK = re.compile(r"^(\d+)/(\d+) Test: (\S+)$", re.M)


# --------------------------------------------------------------------------
# Pure helpers (exercised by tests/run_tier_test.py)
# --------------------------------------------------------------------------

def console_results(text):
    """{gate: (verdict, seconds)} from a ctest console log."""
    out = {}
    for m in DONE.finditer(text):
        verdict = m.group(5).lstrip("*").strip()
        out[m.group(4)] = (verdict, float(m.group(6)))
    return out


def console_running(text):
    """Gates a console log started and never finished."""
    done = set(console_results(text))
    return [m.group(2) for m in STARTED.finditer(text)
            if m.group(2) not in done]


def complete_blocks(text):
    """(header, [(gate, block)]) keeping only the gates whose block ends.

    A killed ctest can leave a gate's block without its `end time` line;
    counting it would record a gate as executed that never finished.
    """
    marks = list(BLOCK.finditer(text))
    if not marks:
        return text, []
    # Each block is announced one line earlier by "N/M Testing: name".
    def block_start(m):
        prev = text.rfind("\n", 0, m.start() - 1)
        line = text[prev + 1:m.start()]
        return prev + 1 if "Testing: " in line else m.start()
    starts = [block_start(m) for m in marks]
    header = text[:starts[0]]
    blocks = []
    for i, m in enumerate(marks):
        end = starts[i + 1] if i + 1 < len(marks) else len(text)
        body = text[starts[i]:end]
        name = m.group(3)
        if f'"{name}" end time:' in body:
            # The trailer after the last block ("End testing: ...") is not
            # part of the gate.
            cut = body.find("\nEnd testing: ")
            blocks.append((name, body if cut < 0 else body[:cut + 1]))
    return header, blocks


def merge_logs(texts):
    """One LastTest-shaped log from several segments; the last word wins."""
    header = ""
    order, kept = [], {}
    for text in texts:
        h, blocks = complete_blocks(text)
        if not header and h.strip():
            header = h
        for name, body in blocks:
            if name not in kept:
                order.append(name)
            kept[name] = body
    return header + "".join(kept[n] for n in order)


def overlay_console(rows, results):
    """Census rows with ctest's own console verdict of Skipped applied.

    A gate that exits with its SKIP_RETURN_CODE leaves "Test Passed." in
    LastTest.log; only its own SKIP line, or the console's ***Skipped,
    tells it from an executed gate (cmake 4.2.3, 2026-12-23). The console
    decides where the log alone would say executed.
    """
    out = []
    for name, status, reason in rows:
        if status == "executed" and results.get(name, ("",))[0] == SKIPPED:
            status, reason = "skipped", "ctest reported Skipped"
        out.append((name, status, reason))
    return out


def census_counts(statuses, roster):
    """({status: count}, never) for one run.

    `statuses` holds one census status per gate in the log; `never` lists
    the roster's gates absent from it. Membership, not a difference of
    lengths: a gate in the log but missing from an older roster (the
    DISABLED gates before 2026-12-23) is counted by its status, never as a
    negative "never ran".
    """
    counts = {"executed": 0, "skipped": 0, "failed": 0, "disabled": 0}
    names = set()
    for name, status in statuses:
        counts[status] = counts.get(status, 0) + 1
        names.add(name)
    return counts, [g for g in roster if g not in names]


def census_line(counts, never, roster_size):
    return (f"{counts['executed']} executed, {counts['skipped']} "
            f"soft-skipped, {counts['failed']} failed, {counts['disabled']} "
            f"disabled (not run), {len(never)} of {roster_size} never ran")


def remaining(roster, merged_text):
    done = {name for name, _ in complete_blocks(merged_text)[1]}
    return [g for g in roster if g not in done]


def exact_regex(names):
    return "^(" + "|".join(re.escape(n) for n in names) + ")$"


def diff_runs(a, b, min_seconds=10.0, ratio=1.25):
    """Compare two {gate: (census_status, seconds)} maps.

    Returns (verdict_changes, only_a, only_b, time_drift); a drift is a gate
    green in both whose time moved by more than `ratio` and `min_seconds`.
    """
    changes, drift = [], []
    for g in sorted(set(a) & set(b)):
        (sa, ta), (sb, tb) = a[g], b[g]
        if sa != sb:
            changes.append((g, sa, sb))
        elif sa == "executed" and ta is not None and tb is not None:
            lo, hi = min(ta, tb), max(ta, tb)
            if hi - lo >= min_seconds and hi > lo * ratio:
                drift.append((g, ta, tb))
    return (changes, sorted(set(a) - set(b)), sorted(set(b) - set(a)), drift)



def parse_env(pairs):
    """{KEY: VALUE} from repeated `--env KEY=VALUE`; a malformed one exits."""
    env = {}
    for pair in pairs or []:
        key, sep, value = pair.partition("=")
        if not sep or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", key):
            sys.exit(f"error: --env wants KEY=VALUE, got '{pair}'")
        env[key] = value
    return env


def env_tag(env):
    return " ".join(f"{k}={v}" for k, v in sorted((env or {}).items()))


def parse_cost(text):
    """{gate: mean seconds} from ctest's CTestCostData.txt."""
    cost = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) == 3:
            try:
                if int(parts[1]) > 0:
                    cost[parts[0]] = float(parts[2])
            except ValueError:
                pass
    return cost


def repair_serial_cost(before, after):
    """ctest's cost file after a `-j1` run, with the means it destroyed.

    A serial ctest does not load the cost file, and still writes it: a gate
    it ran gets `time / (runs + 1)` as its mean, as if every earlier run had
    cost nothing (2026-12-03: `q605_boot_etalon` went from 8.63 s over 103
    runs to 0.53 s over 104 after one 55.6 s run). ctest orders a parallel
    tier by that file. `before` is the file as it stood before the run.
    """
    old = {}
    for line in before.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1].isdigit():
            old[parts[0]] = (int(parts[1]), float(parts[2]))
    out = []
    for line in after.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1].isdigit() and parts[0] in old:
            n, mean = int(parts[1]), float(parts[2])
            n0, mean0 = old[parts[0]]
            if n == n0 + 1 and n0 > 0:
                line = f"{parts[0]} {n} {(mean0 * n0 + mean * n) / n:g}"
        out.append(line)
    return "\n".join(out) + ("\n" if after.endswith("\n") else "")


def slow_gates(results, cost, ratio=2.0, min_seconds=30.0):
    """Green gates that took `ratio` times their baseline, worst first.

    `results` is console_results(); `cost` is {gate: seconds} from a
    comparable earlier run (baseline_times()). A slow green gate is the
    first sign of a busy host or of a slower core, and the last warning
    before a TIMEOUT turns it red for no fault of its own.
    """
    out = [(g, secs, cost[g]) for g, (v, secs) in results.items()
           if v == "Passed" and g in cost
           and secs - cost[g] >= min_seconds and secs > cost[g] * ratio]
    return sorted(out, key=lambda r: r[1] / max(r[2], 0.01), reverse=True)


def time_ratio(a, b, min_seconds=5.0):
    """(median of B/A, gates counted) over the gates executed in both."""
    ratios = [b[g][1] / a[g][1] for g in set(a) & set(b)
              if a[g][0] == b[g][0] == "executed"
              and a[g][1] and b[g][1] and a[g][1] >= min_seconds]
    return (statistics.median(ratios), len(ratios)) if ratios else (None, 0)


def host_warnings(snap):
    """What makes a host unfit to TIME a tier; verdicts stand regardless."""
    out = []
    threads = snap.get("threads") or 1
    bar = threads / 4.0 if threads > 4 else 1.0
    load = snap.get("load1")
    if load is not None and load > bar:
        out.append(f"HOST BUSY: 1-min load {load:.2f} against a bar of "
                   f"{bar:.1f} ({threads} hardware threads / 4)")
    if snap.get("backup_running"):
        out.append("a Time Machine backup is running")
    for name, pcpu in snap.get("busy") or []:
        out.append(f"{name} holds {pcpu:.0f} % of a core")
    free = snap.get("mem_free_pct")
    if free is not None and free < 25:
        out.append(f"{free} % of memory free")
    disk = snap.get("disk_free_gib")
    if disk is not None and disk < 20:
        out.append(f"{disk:.0f} GiB free on the build volume")
    return out


def stability(runs):
    """(stable, lines) for runs = [{name, state, head, tree, label, env,
    roster, table, busy}], table being gate_table()'s map.

    STABLE is a claim about the TREE, so everything that could make two runs
    differ for another reason refuses the verdict instead of weakening it.
    """
    lines, ok = [], True

    def no(text):
        nonlocal ok
        ok = False
        lines.append("NO   " + text)

    if len(runs) < 2:
        no("one run cannot show stability: a verdict needs two runs of the "
           "same tier on the same tree")
    first = runs[0]
    for r in runs:
        if r["state"] != "finished":
            no(f"{r['name']} is {r['state']}, not finished")
    # Content identity where every run recorded it: a dirty tree and the
    # commit that captured it are one tree under two names.
    by_content = all(r.get("content") for r in runs)
    tree_fields = ((("content", "the content of the build inputs"),)
                   if by_content else
                   (("head", "commit"), ("tree", "uncommitted changes")))
    for field, what in tree_fields + (("label", "label"),
                                      ("env", "environment"),
                                      ("roster", "roster")):
        if any(r[field] != first[field] for r in runs[1:]):
            no(f"the runs differ in {what}: they are not runs of one thing")
    for r in runs:
        counts, never = census_counts(
            ((g, s) for g, (s, _) in r["table"].items()), r["roster"])
        size = len(set(r["roster"]) | set(r["table"]))
        lines.append(f"     {r['name']}: "
                     f"{census_line(counts, never, size)}"
                     f"{' — HOST BUSY, times provisional' if r['busy'] else ''}")
        names = sorted(g for g, (s, _) in r["table"].items() if s == "failed")
        if names:
            no(f"{r['name']}: {len(names)} gate(s) failed: "
               + ", ".join(names[:8]) + (" …" if len(names) > 8 else ""))
        if never:
            no(f"{r['name']}: {len(never)} gate(s) of the roster never ran")
    for r in runs[1:]:
        changes, only_a, only_b, drift = diff_runs(first["table"], r["table"])
        for g, sa, sb in changes:
            no(f"{g}: {sa} in {first['name']}, {sb} in {r['name']}")
        for g, ta, tb in drift:
            lines.append(f"TIME {g}: {ta:.1f} s -> {tb:.1f} s"
                         f"{'' if not (first['busy'] or r['busy']) else ' (a busy host)'}")
    # A gate soft-skipped (or DISABLED) in EVERY run did not move, and
    # proved nothing: it is outside the verdict, by name, never silently
    # inside it. A gate skipped in one run only is a verdict change, refused
    # above.
    why = {"skipped": "soft-skipped", "disabled": "DISABLED, not run,"}
    unproved = sorted((g, s) for g, (s, _) in first["table"].items()
                      if s in why
                      and all(r["table"].get(g, ("",))[0] == s
                              for r in runs))
    for g, s in unproved:
        lines.append(f"OUT  {g}: {why[s]} in every run, not covered by "
                     f"the verdict")
    return ok, lines


# --------------------------------------------------------------------------
# Run directories
# --------------------------------------------------------------------------

def read_json(path, default=None):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def write_json(path, data):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=1)
        f.write("\n")
    os.replace(tmp, path)


def read_text(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def alive(pid):
    if not pid:
        return False
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def group_alive(pgid):
    """True while any process of a ctest segment's process group lives."""
    if not pgid:
        return False
    try:
        os.killpg(pgid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def kill_group(pgid, grace=10.0):
    """End a segment's ctest AND the gates it started.

    ctest does not pass a signal on to its gates: on 2026-12-03 a stopped
    tier left three etalons running as orphans beside the next run. Each
    segment's ctest therefore leads its own process group, and stopping or
    resuming a run ends the whole group.
    """
    if not group_alive(pgid):
        return
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(pgid, sig)
        except (ProcessLookupError, PermissionError):
            return
        deadline = time.time() + grace
        while time.time() < deadline:
            if not group_alive(pgid):
                return
            time.sleep(0.2)


def last_group(run):
    segs = segments(run)
    if not segs:
        return None
    return read_json(os.path.join(run, f"segment.{segs[-1]}.json"),
                     {}).get("ctest_pid")


def runs_root(build_dir):
    return os.path.join(build_dir, "tier-runs")


def all_runs(build_dir):
    return sorted(d for d in glob.glob(os.path.join(runs_root(build_dir), "*"))
                  if os.path.exists(os.path.join(d, "meta.json")))


def find_run(build_dir, key):
    if key and os.path.exists(os.path.join(key, "meta.json")):
        return os.path.abspath(key)
    runs = all_runs(build_dir)
    if not runs:
        sys.exit(f"error: no run under {runs_root(build_dir)}")
    if not key:
        return runs[-1]
    hits = [r for r in runs if key in os.path.basename(r)]
    if len(hits) != 1:
        sys.exit(f"error: '{key}' names {len(hits)} runs under "
                 f"{runs_root(build_dir)}")
    return hits[0]


def segments(run):
    out = []
    k = 1
    while os.path.exists(os.path.join(run, f"segment.{k}.json")):
        out.append(k)
        k += 1
    return out


def salvage(run, k, build_dir):
    """Save segment k's per-gate log if its worker died before doing so."""
    dst = os.path.join(run, f"LastTest.{k}.log")
    if os.path.exists(dst):
        return
    seg = read_json(os.path.join(run, f"segment.{k}.json"), {})
    since = seg.get("start", 0) - 2
    tmpdir = os.path.join(build_dir, "Testing", "Temporary")
    cands = [p for p in glob.glob(os.path.join(tmpdir, "LastTest.log*"))
             if os.path.getmtime(p) >= since]
    # Only a log that names this segment's gates is this segment's log: any
    # other ctest invocation in the tree writes the same file names.
    started = {m.group(2) for m in STARTED.finditer(
        read_text(os.path.join(run, f"ctest.{k}.log")))}
    for p in sorted(cands, key=os.path.getmtime, reverse=True):
        text = read_text(p)
        names = {n for n, _ in complete_blocks(text)[1]}
        if names and names <= started:
            with open(dst, "w", encoding="utf-8") as f:
                f.write(text)
            return
    open(dst, "w").close()   # nothing recoverable: its gates run again


def merged_log(run, build_dir):
    texts = []
    for k in segments(run):
        salvage(run, k, build_dir)
        texts.append(read_text(os.path.join(run, f"LastTest.{k}.log")))
    return merge_logs(texts)


def run_state(run):
    """'running', 'finished', 'stopped' or 'dead'."""
    meta = read_json(os.path.join(run, "meta.json"), {})
    end = read_json(os.path.join(run, "end.json"))
    live = alive(meta.get("worker_pid")) or group_alive(last_group(run))
    if live and not end:
        return "running"
    if end:
        return "stopped" if end.get("interrupted") else "finished"
    return "dead"


def gate_table(run, build_dir):
    """{gate: (census_status, seconds)} over every segment of a run."""
    results = {}
    for k in segments(run):
        results.update(console_results(
            read_text(os.path.join(run, f"ctest.{k}.log"))))
    rows = overlay_console(census(merged_log(run, build_dir)), results)
    return {name: (status, results.get(name, (None, None))[1])
            for name, status, _ in rows}


# --------------------------------------------------------------------------
# The detached worker
# --------------------------------------------------------------------------

def git(*args):
    try:
        return subprocess.run(["git", "-C", ROOT, *args], capture_output=True,
                              text=True, check=False).stdout.strip()
    except OSError:
        return ""


# What a build reads. A note under scratchpad/ or a regenerated STATUS.md does
# not make a run a run of another tree.
BUILD_INPUTS = ["CMakeLists.txt", "cmake", "src", "tests", "extern", "tools",
                "share", "dev"]


def tree_id():
    """Fingerprint of the uncommitted changes to the build inputs, or ''.

    Tracked changes by their diff, untracked files by their content: an
    untracked cmake module is part of the build like any other.
    """
    inputs = [p for p in BUILD_INPUTS if os.path.exists(os.path.join(ROOT, p))]
    try:
        diff = subprocess.run(
            ["git", "-C", ROOT, "diff", "HEAD", "--binary", "--", *inputs],
            capture_output=True, check=False).stdout
        new = subprocess.run(
            ["git", "-C", ROOT, "ls-files", "-o", "--exclude-standard", "-z",
             "--", *inputs], capture_output=True, check=False).stdout
    except OSError:
        return ""
    names = sorted(n for n in new.split(b"\0") if n)
    if not diff and not names:
        return ""
    h = hashlib.sha256(diff)
    for name in names:
        h.update(b"\0" + name + b"\0")
        try:
            with open(os.path.join(ROOT.encode(), name), "rb") as f:
                h.update(hashlib.sha256(f.read()).digest())
        except OSError:
            pass
    return h.hexdigest()[:12]


def content_id():
    """Hash of the build inputs AS THEY ARE, committed or not, or ''.

    The commit and the fingerprint name a tree; this names its content. A
    run on a dirty tree and a run on the commit that captured that tree are
    runs of one thing (2026-12-04: bdddae25+ff105e19fa03 and 0be1889a), and
    only the content says so. Git tree ids of each input through a scratch
    index; the real index is not touched.
    """
    inputs = [p for p in BUILD_INPUTS if os.path.exists(os.path.join(ROOT, p))]
    index = os.path.join(ROOT, ".git", f"run-tier-index.{os.getpid()}")
    env = dict(os.environ, GIT_INDEX_FILE=index)

    def g(*args):
        return subprocess.run(["git", "-C", ROOT, *args], env=env,
                              capture_output=True, text=True, check=False)
    try:
        if g("read-tree", "HEAD").returncode or \
                g("add", "-A", "--", *inputs).returncode:
            return ""
        tree = g("write-tree").stdout.strip()
        ids = [g("rev-parse", f"{tree}:{p}").stdout.strip() for p in inputs]
    except OSError:
        return ""
    finally:
        try:
            os.remove(index)
        except OSError:
            pass
    if not tree or not all(ids):
        return ""
    return hashlib.sha256("\n".join(ids).encode()).hexdigest()[:16]


def tree_tag(meta):
    if meta.get("tree"):
        return f"{meta.get('head')}+{meta['tree']}"
    return f"{meta.get('head')}{' +dirty' if meta.get('dirty') else ''}"


def out_of(cmd):
    try:
        return subprocess.run(cmd, capture_output=True, text=True,
                              check=False, timeout=20).stdout
    except (OSError, subprocess.SubprocessError):
        return ""


def host_snapshot(build_dir, own_group=None):
    """The host as a tier finds it. Read by host_warnings()."""
    snap = {"time": time.time(), "threads": os.cpu_count() or 1}
    try:
        snap["load1"] = round(os.getloadavg()[0], 2)
    except OSError:
        pass
    try:
        snap["disk_free_gib"] = round(
            shutil.disk_usage(build_dir).free / 2 ** 30, 1)
    except OSError:
        pass
    if sys.platform == "darwin":
        m = re.search(r"free percentage: (\d+)%", out_of(["memory_pressure"]))
        if m:
            snap["mem_free_pct"] = int(m.group(1))
        snap["backup_running"] = "Running = 1" in out_of(["tmutil", "status"])
        # Scratch images are rewritten by the gigabyte; a tree the backup
        # and the indexer follow makes them compete with the gates.
        watched = [d for d in (build_dir, os.path.join(ROOT, "hdv", "work"))
                   if os.path.isdir(d)
                   and "[Included]" in out_of(["tmutil", "isexcluded", d])]
        snap["backed_up"] = [os.path.relpath(d, ROOT) for d in watched]
    else:
        m = re.search(r"MemTotal:\s+(\d+).*?MemAvailable:\s+(\d+)",
                      read_text("/proc/meminfo"), re.S)
        if m:
            snap["mem_free_pct"] = int(100 * int(m.group(2)) / int(m.group(1)))
    busy = []
    for line in out_of(["ps", "-Ao", "pgid=,pcpu=,comm="]).splitlines():
        parts = line.split(None, 2)
        if len(parts) != 3:
            continue
        try:
            pgid, pcpu = int(parts[0]), float(parts[1].replace(",", "."))
        except ValueError:
            continue
        if pcpu >= 90 and pgid not in (own_group, os.getpgrp()):
            busy.append((os.path.basename(parts[2]), pcpu))
    snap["busy"] = sorted(busy, key=lambda b: -b[1])[:6]
    return snap


def live_cost(build_dir):
    return parse_cost(read_text(os.path.join(
        build_dir, "Testing", "Temporary", "CTestCostData.txt")))


def baseline_times(run, build_dir):
    """{gate: [seconds, run name]}: each gate's latest green time in an
    earlier run of this build tree under the same environment."""
    meta = read_json(os.path.join(run, "meta.json"), {})
    env = meta.get("env") or {}
    out = {}
    for other in reversed(all_runs(build_dir)):
        if os.path.basename(other) >= os.path.basename(run):
            continue
        if (read_json(os.path.join(other, "meta.json"), {}).get("env")
                or {}) != env:
            continue
        for k in segments(other):
            for g, (verdict, secs) in console_results(read_text(
                    os.path.join(other, f"ctest.{k}.log"))).items():
                if verdict == "Passed" and g not in out:
                    out[g] = [secs, os.path.basename(other)]
    return out


def run_baseline(run, build_dir):
    saved = read_json(os.path.join(run, "baseline.json"))
    return saved if saved is not None else baseline_times(run, build_dir)


def eta_cost(run, build_dir):
    """Per-gate seconds for the remaining-time estimate: the baseline where
    there is one, ctest's cost file (as it was before the run) elsewhere."""
    cost = dict(read_json(os.path.join(run, "cost.json"))
                or live_cost(build_dir))
    cost.update({g: v[0] for g, v in run_baseline(run, build_dir).items()})
    return cost


def run_busy(run):
    """Warnings a run's segments started under, oldest first."""
    out = []
    for k in segments(run):
        seg = read_json(os.path.join(run, f"segment.{k}.json"), {})
        out += [w for w in host_warnings(seg.get("host") or {})
                if w not in out]
    return out


def lock_holder():
    lock = read_json(LOCK)
    if lock and alive(lock.get("pid")):
        return lock
    return None


def worker(run):
    meta_path = os.path.join(run, "meta.json")
    meta = read_json(meta_path)
    build_dir = meta["build_dir"]
    meta["worker_pid"] = os.getpid()
    write_json(meta_path, meta)
    os.makedirs(os.path.dirname(LOCK), exist_ok=True)
    if not meta.get("allow_concurrent"):
        write_json(LOCK, {"pid": os.getpid(), "run": run,
                          "label": meta["label"]})

    child = {"proc": None, "interrupted": False}

    def on_term(_sig, _frm):
        child["interrupted"] = True
        if child["proc"] and child["proc"].poll() is None:
            try:   # the whole group: ctest does not forward the signal
                os.killpg(child["proc"].pid, signal.SIGTERM)
            except (ProcessLookupError, PermissionError):
                pass
    signal.signal(signal.SIGTERM, on_term)
    signal.signal(signal.SIGHUP, signal.SIG_IGN)

    if sys.platform == "darwin" and shutil.which("caffeinate"):
        subprocess.Popen(["caffeinate", "-i", "-w", str(os.getpid())])

    def finish(**extra):
        end = {"end": time.time(), "interrupted": child["interrupted"]}
        end.update(extra)
        write_json(os.path.join(run, "end.json"), end)
        lock = read_json(LOCK)
        if lock and lock.get("pid") == os.getpid():
            os.remove(LOCK)

    gate_env = dict(os.environ)
    gate_env.update(meta.get("env") or {})

    def call(cmd, log, seg=None):
        with open(log, "ab") as out:
            # Its own session and process group (pgid == pid): the gates
            # ctest starts can then be ended with it.
            proc = subprocess.Popen(cmd, cwd=ROOT, stdout=out,
                                    stderr=subprocess.STDOUT, env=gate_env,
                                    start_new_session=True)
            child["proc"] = proc
            if seg:
                seg["ctest_pid"] = proc.pid
                write_json(seg["path"], seg)
            while True:
                try:
                    return proc.wait()
                except InterruptedError:
                    continue

    if meta.get("build") and not segments(run):
        rc = call(["cmake", "--build", build_dir, "--parallel",
                   str(meta["build_jobs"])], os.path.join(run, "build.log"))
        if rc != 0 or child["interrupted"]:
            finish(build_exit=rc, exit=1)
            return 1
        # The commit is the one that was BUILT: read it after the build.
        meta["head"] = git("rev-parse", "--short=8", "HEAD")
        meta["dirty"] = bool(git("status", "--porcelain", "-uno"))
        meta["tree"] = tree_id()
        meta["content"] = content_id()
        write_json(meta_path, meta)

    cost_path = os.path.join(run, "cost.json")
    if not os.path.exists(cost_path):   # before ctest averages this run in
        write_json(cost_path, live_cost(build_dir))
        write_json(os.path.join(run, "baseline.json"),
                   baseline_times(run, build_dir))

    select = ["-L", meta["label"]]
    if meta.get("regex"):
        select += ["-R", meta["regex"]]
    if not meta.get("roster"):
        listing = subprocess.run(
            ["ctest", "--test-dir", build_dir, "-N", *select],
            capture_output=True, text=True, check=False).stdout
        meta["roster"] = [m.group(2) for m in LISTED.finditer(listing)]
        write_json(meta_path, meta)
    todo = remaining(meta["roster"], merged_log(run, build_dir))
    if not todo:
        finish(exit=0, note="nothing left to run")
        return 0

    k = len(segments(run)) + 1
    seg = {"path": os.path.join(run, f"segment.{k}.json"),
           "start": time.time(), "gates": len(todo),
           "host": host_snapshot(build_dir)}
    write_json(seg["path"], seg)
    cost_file = os.path.join(build_dir, "Testing", "Temporary",
                             "CTestCostData.txt")
    cost_before = read_text(cost_file)
    cmd = ["ctest", "--test-dir", build_dir, "-j", str(meta["jobs"])]
    if len(todo) == len(meta["roster"]):
        cmd += select
    else:
        cmd += ["-R", exact_regex(todo)]
    rc = call(cmd, os.path.join(run, f"ctest.{k}.log"), seg)
    if child["interrupted"]:
        kill_group(seg.get("ctest_pid"))
    if meta["jobs"] == 1 and cost_before:
        with open(cost_file + ".tmp", "w", encoding="utf-8") as f:
            f.write(repair_serial_cost(cost_before, read_text(cost_file)))
        os.replace(cost_file + ".tmp", cost_file)
    last = os.path.join(build_dir, "Testing", "Temporary", "LastTest.log")
    if not child["interrupted"] and os.path.exists(last):
        shutil.copyfile(last, os.path.join(run, f"LastTest.{k}.log"))
    else:
        salvage(run, k, build_dir)
    seg["end"] = time.time()
    seg["exit"] = rc
    write_json(seg["path"], seg)
    with open(os.path.join(run, "LastTest.merged.log"), "w",
              encoding="utf-8") as f:
        f.write(merged_log(run, build_dir))
    finish(exit=rc)
    return rc


def detach(run):
    """Start the worker in its own session, reparented to init."""
    pid = os.fork()
    if pid:
        os.waitpid(pid, 0)
        return
    os.setsid()
    if os.fork():
        os._exit(0)
    log = os.open(os.path.join(run, "worker.log"),
                  os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o644)
    null = os.open(os.devnull, os.O_RDONLY)
    os.dup2(null, 0)
    os.dup2(log, 1)
    os.dup2(log, 2)
    os.execv(sys.executable, [sys.executable, os.path.abspath(__file__),
                              "_worker", run])


# --------------------------------------------------------------------------
# Commands
# --------------------------------------------------------------------------

def refuse_if_busy(allow):
    holder = lock_holder()
    if holder and not allow:
        sys.exit(f"error: a tier is alive on this source tree (pid "
                 f"{holder['pid']}, -L '{holder['label']}', {holder['run']}).\n"
                 f"Two tiers share hdv/work/ and the scratch images; pass "
                 f"--allow-concurrent only for disjoint labels.")


def cmd_start(args):
    build_dir = os.path.abspath(args.build_dir)
    if not os.path.exists(os.path.join(build_dir, "CMakeCache.txt")):
        sys.exit(f"error: {build_dir} is not a configured build tree")
    refuse_if_busy(args.allow_concurrent)
    env = parse_env(args.env)
    warnings = host_warnings(host_snapshot(build_dir))
    for w in warnings:
        print(f"  host      {w}")
    if warnings and args.require_quiet:
        sys.exit("error: --require-quiet and the host is not; nothing "
                 "started")
    if warnings:
        print("  host      the run keeps its verdicts; its times will be "
              "noted HOST BUSY")
    head = git("rev-parse", "--short=8", "HEAD") or "nogit"
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    run = os.path.join(runs_root(build_dir), f"{stamp}-{head}")
    os.makedirs(run)
    write_json(os.path.join(run, "meta.json"), {
        "label": args.label, "regex": args.regex, "jobs": args.jobs,
        "build": not args.no_build, "build_jobs": args.build_jobs,
        "build_dir": build_dir, "start": time.time(),
        "head": head, "dirty": bool(git("status", "--porcelain", "-uno")),
        "tree": tree_id(), "content": content_id(), "env": env,
        "host": target_arch(build_dir),
        "allow_concurrent": args.allow_concurrent})
    detach(run)
    print(f"started {run}\n  follow with: tools/run_tier.py status")
    return 0


def target_arch(build_dir, fallback=None):
    """The architecture the tree's binaries run as. A Rosetta tree on Apple
    Silicon is x86_64 while os.uname() says arm64: CMakeCache.txt decides."""
    try:
        with open(os.path.join(build_dir or "", "CMakeCache.txt"),
                  encoding="utf-8", errors="replace") as f:
            m = re.search(r"^CMAKE_OSX_ARCHITECTURES:[^=]*=([^;\r\n]+)$",
                          f.read(), re.M)
        if m:
            return m.group(1).strip()
    except OSError:
        pass
    return fallback or platform.machine()


def cmd_resume(args):
    build_dir = os.path.abspath(args.build_dir)
    run = find_run(build_dir, args.run)
    state = run_state(run)
    if state == "running":
        sys.exit(f"error: {run} is still running")
    meta = read_json(os.path.join(run, "meta.json"))
    refuse_if_busy(meta.get("allow_concurrent"))
    head = git("rev-parse", "--short=8", "HEAD")
    if head != meta.get("head") and not args.force:
        sys.exit(f"error: the run was built at {meta.get('head')}, the tree "
                 f"is at {head}: a resumed run would mix two commits "
                 f"(--force to do it anyway; the note will say so)")
    tree = tree_id()
    if "tree" in meta and tree != meta["tree"] and not args.force:
        sys.exit(f"error: the uncommitted changes to the build inputs moved "
                 f"since the run was built ({meta['tree'] or 'clean'} -> "
                 f"{tree or 'clean'}): a resumed run would mix two trees "
                 f"(--force to do it anyway; the note will say so)")
    if head != meta.get("head") or tree != meta.get("tree", tree):
        meta.setdefault("resumed_at", []).append(
            f"{head}+{tree}" if tree else head)
    kill_group(last_group(run))   # gates orphaned by a killed worker
    end = os.path.join(run, "end.json")
    if os.path.exists(end):
        os.remove(end)
    # A resume never rebuilds: the binaries are the ones the run started on.
    meta["build"] = False
    write_json(os.path.join(run, "meta.json"), meta)
    detach(run)
    print(f"resumed {run} (was {state})")
    return 0


def cmd_stop(args):
    run = find_run(os.path.abspath(args.build_dir), args.run)
    meta = read_json(os.path.join(run, "meta.json"), {})
    if run_state(run) != "running":
        sys.exit(f"error: {run} is not running")
    try:
        os.kill(meta["worker_pid"], signal.SIGTERM)
    except (ProcessLookupError, KeyError, TypeError):
        pass    # the worker is gone and its ctest runs on unattended
    deadline = time.time() + 30
    while time.time() < deadline and alive(meta.get("worker_pid")):
        time.sleep(0.5)
    kill_group(last_group(run))
    if not os.path.exists(os.path.join(run, "end.json")):
        # Nobody was left to write the end record: the stop writes it.
        write_json(os.path.join(run, "end.json"),
                   {"end": time.time(), "interrupted": True,
                    "note": "stopped without a worker"})
    state = run_state(run)
    print(f"{run} is {state}; `resume` continues it")
    if state == "running":
        return 1
    return 0


def fmt_secs(s):
    s = int(s)
    return f"{s // 3600} h {s % 3600 // 60:02d}" if s >= 3600 \
        else f"{s // 60} min {s % 60:02d}"


def cost_estimate(build_dir, names, jobs, cost):
    """Rough remaining wall time from ctest's own cost file, or None.

    A gate holds `slots` of the `-j` budget (PROCESSORS, from the manifest),
    so a tier of heavy gates runs far less than `jobs` wide.
    """
    slots = {}
    rows = read_text(os.path.join(build_dir,
                                  "pom68k_gate_manifest.tsv")).splitlines()
    if rows:
        head = rows[0].split("\t")
        if "slots" in head:
            col = head.index("slots")
            for row in rows[1:]:
                cells = row.split("\t")
                if len(cells) > col and cells[col].isdigit():
                    slots[cells[0]] = int(cells[col])
    jobs = max(jobs, 1)
    known = [n for n in names if n in cost]
    if not known or len(known) < len(names) / 2:
        return None
    work = sum(cost[n] * min(slots.get(n, 1), jobs) for n in known)
    work *= len(names) / len(known)
    return max(work / jobs, max(cost[n] for n in known))


def cmd_status(args):
    build_dir = os.path.abspath(args.build_dir)
    run = find_run(build_dir, args.run)
    meta = read_json(os.path.join(run, "meta.json"), {})
    state = run_state(run)
    build_dir = meta.get("build_dir", build_dir)
    segs = segments(run)
    console = "".join(read_text(os.path.join(run, f"ctest.{k}.log"))
                      for k in segs)
    results = console_results(console)
    roster = meta.get("roster") or []
    reds = sorted(g for g, (v, _) in results.items() if v not in NOT_RED)
    cost = eta_cost(run, build_dir)
    base = run_baseline(run, build_dir)
    print(f"{run}\n  state     {state.upper()}"
          f"{'  (no end record, no live process: `resume` continues it)' if state == 'dead' else ''}")
    print(f"  tree      {tree_tag(meta)} on {target_arch(meta.get('build_dir'), meta.get('host'))}, "
          f"-L '{meta.get('label')}' -j{meta.get('jobs')}, "
          f"{len(segs)} segment(s)")
    if meta.get("env"):
        print(f"  env       {env_tag(meta['env'])}")
    for w in run_busy(run):
        print(f"  host      {w}")
    if not segs:
        phase = "building" if state == "running" else "never reached ctest"
        print(f"  progress  {phase} (build.log)")
    else:
        print(f"  progress  {len(results)}/{len(set(roster) | set(results))}"
              f" gates finished, "
              f"{len(reds)} not green")
    if state == "running" and segs:
        running = console_running(
            read_text(os.path.join(run, f"ctest.{segs[-1]}.log")))
        if running:
            print(f"  running   {', '.join(running)}")
        left = [g for g in roster if g not in results]
        eta = cost_estimate(build_dir, left, meta.get("jobs", 1), cost)
        if eta is not None:
            print(f"  remaining about {fmt_secs(eta)} (rough; "
                  f"{sum(1 for g in left if g in base)} of {len(left)} gates "
                  f"timed by an earlier run, the others by ctest's cost "
                  f"file)")
    for g in reds:
        print(f"  RED       {g}: {results[g][0]}")
    for g, secs, usual in slow_gates(results,
                                     {g: v[0] for g, v in base.items()}):
        print(f"  SLOW      {g}: {secs:.0f} s against {usual:.0f} s in "
              f"{base[g][1]} (x{secs / max(usual, 0.01):.1f})")
    if state in ("finished", "stopped", "dead") and segs:
        rows = overlay_console(census(merged_log(run, build_dir)), results)
        counts, never = census_counts(((n, s) for n, s, _ in rows), roster)
        size = len(set(roster) | {n for n, _, _ in rows})
        print(f"  census    {census_line(counts, never, size)}")
        for name, status, reason in rows:
            if status == "skipped":
                print(f"  SKIP      {name}: {reason}")
    return 0 if state in ("running", "finished") and not reds else 1


def run_note(run, build_dir):
    meta = read_json(os.path.join(run, "meta.json"), {})
    segs = [read_json(os.path.join(run, f"segment.{k}.json"), {})
            for k in segments(run)]
    wall = sum(s.get("end", s.get("start", 0)) - s.get("start", 0)
               for s in segs)
    note = (f"-L '{meta.get('label')}' -j{meta.get('jobs')} at "
            f"{tree_tag(meta)}, {int(wall)} s wall")
    if meta.get("env"):
        note += f", env {env_tag(meta['env'])}"
    if run_busy(run):
        note += ", HOST BUSY (times provisional)"
    if len(segs) > 1:
        note += f", {len(segs)} segments (resumed)"
    if meta.get("resumed_at"):
        note += f", resumed on {'/'.join(meta['resumed_at'])}"
    rows = census(merged_log(run, build_dir))
    _, never = census_counts(((n, s) for n, s, _ in rows),
                             meta.get("roster") or [])
    if never:
        note += f", {len(never)} gate(s) of the roster never ran"
    return note


def cmd_record(args):
    build_dir = os.path.abspath(args.build_dir)
    run = find_run(build_dir, args.run)
    state = run_state(run)
    if state != "finished":
        sys.exit(f"error: {run} is {state}; only a finished run is recorded")
    meta = read_json(os.path.join(run, "meta.json"), {})
    build_dir = meta.get("build_dir", build_dir)
    log = os.path.join(run, "LastTest.merged.log")
    with open(log, "w", encoding="utf-8") as f:
        f.write(merged_log(run, build_dir))
    note = run_note(run, build_dir)
    if args.note:
        note = f"{args.note}; {note}"
    return subprocess.call([sys.executable,
                            os.path.join(ROOT, "tools", "status_md.py"),
                            "--build-dir", build_dir, "--record-run",
                            "--log", log, "--note", note])


def cmd_diff(args):
    build_dir = os.path.abspath(args.build_dir)
    ra, rb = find_run(build_dir, args.a), find_run(build_dir, args.b)
    ma = read_json(os.path.join(ra, "meta.json"), {})
    mb = read_json(os.path.join(rb, "meta.json"), {})
    a = gate_table(ra, ma.get("build_dir", build_dir))
    b = gate_table(rb, mb.get("build_dir", build_dir))
    changes, only_a, only_b, drift = diff_runs(a, b)
    for tag, r, m, t in (("A", ra, ma, a), ("B", rb, mb, b)):
        print(f"{tag} {os.path.basename(r)}  {tree_tag(m)}  {len(t)} gates"
              f"{'  env ' + env_tag(m['env']) if m.get('env') else ''}"
              f"{'  HOST BUSY' if run_busy(r) else ''}")
    for g, sa, sb in changes:
        print(f"VERDICT  {g}: {sa} -> {sb}")
    for g in only_a:
        print(f"ONLY A   {g}")
    for g in only_b:
        print(f"ONLY B   {g}")
    for g, ta, tb in drift:
        print(f"TIME     {g}: {ta:.1f} s -> {tb:.1f} s")
    ratio, counted = time_ratio(a, b)
    if ratio is not None:
        print(f"\nmedian time B/A x{ratio:.2f} over {counted} gates executed "
              f"in both (5 s and more)")
    same = len(set(a) & set(b)) - len(changes)
    print(f"{same} gates with the same verdict, {len(changes)} changed, "
          f"{len(only_a)}+{len(only_b)} in one run only, "
          f"{len(drift)} time drift(s)")
    return 1 if changes or only_a or only_b else 0


def cmd_verdict(args):
    build_dir = os.path.abspath(args.build_dir)
    runs = []
    for key in args.runs:
        run = find_run(build_dir, key)
        meta = read_json(os.path.join(run, "meta.json"), {})
        runs.append({
            "name": os.path.basename(run), "state": run_state(run),
            "head": meta.get("head"), "tree": meta.get("tree", ""),
            "content": meta.get("content", ""),
            "label": (meta.get("label"), meta.get("regex")),
            "env": meta.get("env") or {}, "roster": meta.get("roster") or [],
            "table": gate_table(run, meta.get("build_dir", build_dir)),
            "busy": bool(run_busy(run))})
    ok, lines = stability(runs)
    print("\n".join(lines))
    last = runs[-1]
    executed = sum(1 for s, _ in last["table"].values() if s == "executed")
    print(f"\n{'STABLE' if ok else 'NOT STABLE'}: {len(runs)} run(s) of "
          f"-L '{last['label'][0]}' at "
          f"{last['head']}{'+' + last['tree'] if last['tree'] else ''}"
          f"{' (content ' + last['content'] + ')' if last['content'] else ''}"
          f"{', env ' + env_tag(last['env']) if last['env'] else ''}; "
          f"{executed} of {len(set(last['roster']) | set(last['table']))} "
          f"gates executed")
    return 0 if ok else 1


def cmd_host(args):
    build_dir = os.path.abspath(args.build_dir)
    snap = host_snapshot(build_dir)
    print(f"  load      {snap.get('load1')} (1 min) on {snap['threads']} "
          f"threads; {snap.get('mem_free_pct')} % memory free; "
          f"{snap.get('disk_free_gib')} GiB free")
    warnings = host_warnings(snap)
    for w in warnings:
        print(f"  host      {w}")
    for d in snap.get("backed_up") or []:
        print(f"  advice    {d}/ is backed up by Time Machine while gates "
              f"rewrite it: `tmutil addexclusion {d}` (and a "
              f"`.metadata_never_index` file keeps Spotlight out)")
    holder = lock_holder()
    if holder:
        print(f"  tier      alive: pid {holder['pid']}, {holder['run']}")
    print("  verdict   " + ("quiet: times from a tier started now are "
                            "quotable" if not warnings else
                            "not quiet: verdicts stand, times are provisional"))
    return 1 if warnings else 0


def cmd_list(args):
    build_dir = os.path.abspath(args.build_dir)
    for run in all_runs(build_dir):
        meta = read_json(os.path.join(run, "meta.json"), {})
        print(f"{os.path.basename(run)}  {run_state(run):<8}  "
              f"{tree_tag(meta):<22} -L '{meta.get('label')}' "
              f"-j{meta.get('jobs')}"
              f"{'  env ' + env_tag(meta['env']) if meta.get('env') else ''}")
    return 0


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "_worker":
        return worker(sys.argv[2])
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build-dir", default=os.path.join(ROOT, "build"))
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("start", help="build, then run a tier detached")
    p.add_argument("-L", "--label", required=True,
                   help="ctest label regex, e.g. 'm040|m030|etalon'")
    p.add_argument("-R", "--regex", help="optional ctest name regex")
    p.add_argument("-j", "--jobs", type=int, default=3)
    p.add_argument("--build-jobs", type=int, default=4,
                   help="bounded on purpose: an unbounded build exhausts "
                        "memory")
    p.add_argument("--no-build", action="store_true")
    p.add_argument("--allow-concurrent", action="store_true",
                   help="run beside a live tier; only for disjoint labels")
    p.add_argument("--env", action="append", metavar="KEY=VALUE",
                   help="set for every gate and recorded with the run, e.g. "
                        "POM68K_CPU_ENGINE=jit; repeatable")
    p.add_argument("--require-quiet", action="store_true",
                   help="refuse to start on a busy host (see `host`)")
    p.set_defaults(fn=cmd_start)

    for name, fn, text in (
            ("status", cmd_status, "progress, reds, census"),
            ("stop", cmd_stop, "stop a running tier; it can be resumed"),
            ("record", cmd_record, "append a finished run to STATUS.md")):
        p = sub.add_parser(name, help=text)
        p.add_argument("run", nargs="?")
        if name == "record":
            p.add_argument("--note", default="")
        p.set_defaults(fn=fn)

    p = sub.add_parser("resume", help="run the gates a dead run never "
                                      "finished")
    p.add_argument("run", nargs="?")
    p.add_argument("--force", action="store_true",
                   help="resume although HEAD moved since the run was built")
    p.set_defaults(fn=cmd_resume)

    p = sub.add_parser("diff", help="verdict changes and time drift "
                                    "between two runs")
    p.add_argument("a")
    p.add_argument("b")
    p.set_defaults(fn=cmd_diff)

    p = sub.add_parser("verdict", help="STABLE or NOT STABLE over two or "
                                       "more runs of one tier on one tree")
    p.add_argument("runs", nargs="+")
    p.set_defaults(fn=cmd_verdict)

    p = sub.add_parser("host", help="is this host fit to time a tier?")
    p.set_defaults(fn=cmd_host)

    p = sub.add_parser("list", help="every run of this build tree")
    p.set_defaults(fn=cmd_list)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
