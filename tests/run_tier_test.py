#!/usr/bin/env python3
# POM68K — Macintosh 68k emulator
# VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
"""Hold tools/run_tier.py's reading of ctest logs: what a resumed run keeps,
what it runs again, and what two runs are said to disagree on."""
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
SPEC = importlib.util.spec_from_file_location("run_tier", TOOLS / "run_tier.py")
tier = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(tier)

HEADER = "Start testing: Dec 03 20:42 +04\n" + "-" * 58 + "\n"


def block(i, n, name, output="ok", passed=True, ended=True):
    text = (f"{i}/{n} Testing: {name}\n{i}/{n} Test: {name}\n"
            f"Command: \"/b/{name}\"\nDirectory: /b\n"
            f"\"{name}\" start time: Dec 03 20:42 +04\nOutput:\n"
            + "-" * 58 + f"\n{output}\n<end of output>\n")
    if ended:
        text += (f"Test time =   1.00 sec\n" + "-" * 58 + "\n"
                 f"Test {'Passed' if passed else 'Failed'}.\n"
                 f"\"{name}\" end time: Dec 03 20:42 +04\n"
                 f"\"{name}\" time elapsed: 00:00:01\n" + "-" * 58 + "\n\n")
    return text


CONSOLE = """Test project /b
        Start 113: a_etalon
        Start 446: b_etalon
  1/4 Test #113: a_etalon .........................   Passed  329.99 sec
        Start   7: c_test
  2/4 Test #446: b_etalon .........................***Failed   12.50 sec
        Start   9: d_etalon
  3/4 Test   #7: c_test ...........................***Timeout 600.01 sec
"""


# What ctest writes for a gate with the DISABLED property: a LastTest block
# with an empty command that says "Test Passed.", a console "Not Run" line,
# and a `ctest -N` entry suffixed "(Disabled)" (20261222-205028-6ce7a8dd:
# 13 held JIT gates counted as executed and as a -13 "never ran").
def disabled_block(i, n, name):
    return (f"{i}/{n} Testing: {name}\n{i}/{n} Test: {name}\n"
            f"Command: \"\"\nDirectory: /b\n"
            f"\"{name}\" start time: \nOutput:\n" + "-" * 58 +
            "\n<end of output>\nTest time =   0.00 sec\n" + "-" * 58 +
            f"\nTest Passed.\n\"{name}\" end time: Dec 03 20:42 +04\n"
            f"\"{name}\" time elapsed: 00:00:00\n" + "-" * 58 + "\n\n")


class DisabledTest(unittest.TestCase):
    LISTING = ("Test project /b\n  Test  #12: a_test\n"
               "  Test #453: held_test (Disabled)\n\nTotal Tests: 2\n")
    CONSOLE = ("374/500 Test #453: held_test ......................"
               "***Not Run (Disabled)   0.00 sec\n")

    def test_the_listing_keeps_a_disabled_gate_in_the_roster(self):
        self.assertEqual([m.group(2) for m in
                          tier.LISTED.finditer(self.LISTING)],
                         ["a_test", "held_test"])

    def test_the_console_reports_it_finished_and_not_red(self):
        r = tier.console_results(self.CONSOLE)
        self.assertEqual(r["held_test"], (tier.DISABLED, 0.0))

    def test_the_census_does_not_count_it_executed(self):
        log = HEADER + block(1, 2, "a_test") + disabled_block(2, 2,
                                                              "held_test")
        rows = {n: s for n, s, _ in tier.census(log)}
        self.assertEqual(rows, {"a_test": "executed",
                                "held_test": "disabled"})
        self.assertEqual(tier.remaining(["a_test", "held_test"], log), [])

    def test_never_ran_is_membership_not_a_difference(self):
        statuses = [("a_test", "executed"), ("held_test", "disabled")]
        # A roster written before the fix lacks the DISABLED gate.
        counts, never = tier.census_counts(statuses, ["a_test"])
        self.assertEqual(never, [])
        self.assertEqual((counts["executed"], counts["disabled"]), (1, 1))
        counts, never = tier.census_counts(statuses[:1],
                                           ["a_test", "held_test", "c"])
        self.assertEqual(never, ["held_test", "c"])
        self.assertEqual(tier.census_line(counts, never, 3),
                         "1 executed, 0 soft-skipped, 0 failed, 0 disabled "
                         "(not run), 2 of 3 never ran")

    def test_status_md_records_it_in_the_log_column_only(self):
        spec = importlib.util.spec_from_file_location(
            "status_md", TOOLS / "status_md.py")
        smd = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(smd)
        log = HEADER + block(1, 2, "a_test") + disabled_block(2, 2,
                                                              "held_test")
        with tempfile.NamedTemporaryFile("w", suffix=".log",
                                         delete=False) as f:
            f.write(log)
        try:
            row = smd.record_run(f.name, "x86_64", "default", "tier")
        finally:
            Path(f.name).unlink()
        self.assertEqual(row, "| Dec 03 20:42 +04 | x86_64 | default | 2 | "
                              "1 | 0 | 0 | tier; 1 gate(s) DISABLED in "
                              "CMake, in the log but not run |")


# What ctest writes for a gate it skipped itself, measured with cmake 4.2.3
# on 2026-12-23 (a throw-away project: one add_test exiting 77 under
# SKIP_RETURN_CODE 77, one matching its SKIP_REGULAR_EXPRESSION): the
# console says ***Skipped for both; LastTest.log says "Test Passed." for the
# return code and a "Test Pass Reason:" for the expression; `ctest -N` lists
# both like any other gate. ctest exits 0.
def regex_skip_block(i, n, name, output):
    return (f"{i}/{n} Testing: {name}\n{i}/{n} Test: {name}\n"
            f"Command: \"/b/{name}\"\nDirectory: /b\n"
            f"\"{name}\" start time: Dec 03 20:42 +04\nOutput:\n" + "-" * 58 +
            f"\n{output}\n<end of output>\nTest time =   0.00 sec\n" + "-" * 58 +
            "\nTest Pass Reason:\nSkip regular expression found in output. "
            "Regex=[^machfs missing]\n"
            f"\"{name}\" end time: Dec 03 20:42 +04\n"
            f"\"{name}\" time elapsed: 00:00:00\n" + "-" * 58 + "\n\n")


class CtestSkippedTest(unittest.TestCase):
    LISTING = ("Test project /b\n  Test  #12: a_test\n"
               "  Test  #35: dir2hfs_selftest\n\nTotal Tests: 2\n")
    CONSOLE = ("    Start 35: dir2hfs_selftest\n"
               "1/3 Test #35: dir2hfs_selftest .................***Skipped"
               "   0.01 sec\n"
               "2/3 Test #36: quiet_skip_test ..................***Skipped"
               "   0.00 sec\n"
               "3/3 Test #12: a_test ...........................   Passed"
               "    1.00 sec\n")

    def log(self):
        return (HEADER + block(1, 4, "dir2hfs_selftest",
                               output="SKIP: machfs not installed "
                                      "(.venv-tools)")
                # exit 77 under SKIP_RETURN_CODE and no SKIP line printed
                + block(2, 4, "quiet_skip_test", output="")
                + regex_skip_block(3, 4, "regex_skip_test",
                                   "machfs missing")
                + block(4, 4, "a_test"))

    def test_the_listing_keeps_it_in_the_roster(self):
        self.assertEqual([m.group(2) for m in
                          tier.LISTED.finditer(self.LISTING)],
                         ["a_test", "dir2hfs_selftest"])

    def test_the_console_reports_it_finished_and_not_red(self):
        r = tier.console_results(self.CONSOLE)
        self.assertEqual(r["dir2hfs_selftest"], (tier.SKIPPED, 0.01))
        self.assertNotIn("dir2hfs_selftest", tier.console_running(
            self.CONSOLE))
        self.assertEqual([g for g, (v, _) in r.items()
                          if v not in tier.NOT_RED], [])

    def test_the_census_counts_it_skipped_never_executed(self):
        rows = tier.census(self.log())
        self.assertEqual({n: (s, why) for n, s, why in rows}, {
            "dir2hfs_selftest": ("skipped", "machfs not installed "
                                            "(.venv-tools)"),
            # LastTest.log alone cannot tell this one from a pass ...
            "quiet_skip_test": ("executed", ""),
            "regex_skip_test": ("skipped", "ctest SKIP_REGULAR_EXPRESSION"),
            "a_test": ("executed", "")})
        # ... the console can, and decides.
        rows = tier.overlay_console(rows, tier.console_results(self.CONSOLE))
        counts, never = tier.census_counts(((n, s) for n, s, _ in rows),
                                           ["a_test", "dir2hfs_selftest",
                                            "quiet_skip_test",
                                            "regex_skip_test"])
        self.assertEqual(tier.census_line(counts, never, 4),
                         "1 executed, 3 soft-skipped, 0 failed, 0 disabled "
                         "(not run), 0 of 4 never ran")
        self.assertEqual(dict((n, s) for n, s, _ in rows)["quiet_skip_test"],
                         "skipped")

    def test_a_skip_line_does_not_hide_a_red(self):
        # exit 77 WITHOUT SKIP_RETURN_CODE: ctest says ***Failed.
        log = HEADER + block(1, 1, "no_prop_test", output="SKIP: x",
                             passed=False)
        self.assertEqual([s for _, s, _ in tier.census(log)], ["failed"])

    def test_status_and_table_of_a_finished_run(self):
        import contextlib
        import io
        import json
        with tempfile.TemporaryDirectory() as d:
            run_dir = Path(d) / "tier-runs" / "20261223-000000-abc"
            run_dir.mkdir(parents=True)
            roster = ["a_test", "dir2hfs_selftest", "quiet_skip_test",
                      "regex_skip_test"]
            (run_dir / "meta.json").write_text(json.dumps(
                {"build_dir": d, "roster": roster, "label": "asset-none",
                 "jobs": 1, "head": "abc", "tree": ""}))
            (run_dir / "end.json").write_text(json.dumps(
                {"end": 1.0, "interrupted": False}))
            (run_dir / "segment.1.json").write_text("{}")
            (run_dir / "LastTest.1.log").write_text(self.log())
            (run_dir / "ctest.1.log").write_text(
                self.CONSOLE + "4/4 Test #37: regex_skip_test ....."
                "***Skipped   0.00 sec\n")
            table = tier.gate_table(str(run_dir), d)
            self.assertEqual({g: s for g, (s, _) in table.items()},
                             {"a_test": "executed",
                              "dir2hfs_selftest": "skipped",
                              "quiet_skip_test": "skipped",
                              "regex_skip_test": "skipped"})
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = tier.cmd_status(type("A", (), {"build_dir": d,
                                                    "run": None})())
            text = out.getvalue()
            self.assertEqual(rc, 0, text)
            self.assertNotIn("RED", text)
            self.assertIn("4/4 gates finished, 0 not green", text)
            self.assertIn("1 executed, 3 soft-skipped, 0 failed", text)

    def test_status_md_records_it_skipped(self):
        spec = importlib.util.spec_from_file_location(
            "status_md", TOOLS / "status_md.py")
        smd = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(smd)
        # The log alone: the SKIP line and the pass reason are seen; a
        # quiet exit 77 is not (only the console says so).
        log = HEADER + "".join(b for b in (
            block(1, 3, "dir2hfs_selftest", output="SKIP: machfs not "
                                                   "installed (.venv-tools)"),
            regex_skip_block(2, 3, "regex_skip_test", "machfs missing"),
            block(3, 3, "a_test")))
        with tempfile.NamedTemporaryFile("w", suffix=".log",
                                         delete=False) as f:
            f.write(log)
        try:
            row = smd.record_run(f.name, "x86_64", "default", "tier")
        finally:
            Path(f.name).unlink()
        self.assertEqual(row, "| Dec 03 20:42 +04 | x86_64 | default | 3 | "
                              "1 | 2 | 0 | tier |")


class ConsoleTest(unittest.TestCase):
    def test_verdicts_and_times(self):
        r = tier.console_results(CONSOLE)
        self.assertEqual(r["a_etalon"], ("Passed", 329.99))
        self.assertEqual(r["b_etalon"], ("Failed", 12.5))
        self.assertEqual(r["c_test"], ("Timeout", 600.01))
        self.assertNotIn("d_etalon", r)

    def test_a_started_gate_without_a_verdict_is_running(self):
        self.assertEqual(tier.console_running(CONSOLE), ["d_etalon"])


class MergeTest(unittest.TestCase):
    def test_an_unfinished_block_is_not_a_result(self):
        log = HEADER + block(1, 3, "a") + block(2, 3, "b", ended=False)
        _, blocks = tier.complete_blocks(log)
        self.assertEqual([n for n, _ in blocks], ["a"])
        self.assertEqual(tier.remaining(["a", "b", "c"], log), ["b", "c"])

    def test_segments_merge_into_one_census(self):
        first = HEADER + block(1, 3, "a") + block(2, 3, "b", ended=False)
        second = ("Start testing: Dec 03 23:00 +04\n" + "-" * 58 + "\n"
                  + block(1, 2, "b", output="SKIP: no ROM")
                  + block(2, 2, "c", passed=False)
                  + "End testing: Dec 03 23:10 +04\n")
        merged = tier.merge_logs([first, second])
        rows = {n: s for n, s, _ in tier.census(merged)}
        self.assertEqual(rows, {"a": "executed", "b": "skipped",
                                "c": "failed"})
        # The run is dated by its FIRST segment, as status_md.py reads it.
        self.assertTrue(merged.startswith("Start testing: Dec 03 20:42"))
        self.assertEqual(merged.count("Start testing:"), 1)
        self.assertEqual(tier.remaining(["a", "b", "c"], merged), [])

    def test_an_empty_salvage_keeps_nothing(self):
        self.assertEqual(tier.merge_logs(["", ""]), "")
        self.assertEqual(tier.remaining(["a"], ""), ["a"])

    def test_resume_selects_exact_names(self):
        import re
        rx = re.compile(tier.exact_regex(["q605_boot_etalon", "lc3_test"]))
        self.assertTrue(rx.search("q605_boot_etalon"))
        self.assertFalse(rx.search("jit_q605_boot_etalon"))
        self.assertFalse(rx.search("lc3_test_extra"))


class DiffTest(unittest.TestCase):
    def test_verdict_change_membership_and_drift(self):
        a = {"same": ("executed", 100.0), "flaky": ("executed", 50.0),
             "slow": ("executed", 100.0), "noise": ("executed", 2.0),
             "gone": ("executed", 1.0)}
        b = {"same": ("executed", 104.0), "flaky": ("failed", 50.0),
             "slow": ("executed", 180.0), "noise": ("executed", 5.0),
             "new": ("skipped", None)}
        changes, only_a, only_b, drift = tier.diff_runs(a, b)
        self.assertEqual(changes, [("flaky", "executed", "failed")])
        self.assertEqual((only_a, only_b), (["gone"], ["new"]))
        # 2 s -> 5 s is a ratio, not a drift: under the absolute floor.
        self.assertEqual(drift, [("slow", 100.0, 180.0)])


class IdentityTest(unittest.TestCase):
    def test_env_pairs(self):
        env = tier.parse_env(["POM68K_CPU_ENGINE=jit", "B=a=b", "A="])
        self.assertEqual(env, {"POM68K_CPU_ENGINE": "jit", "B": "a=b",
                               "A": ""})
        self.assertEqual(tier.env_tag(env), "A= B=a=b POM68K_CPU_ENGINE=jit")
        self.assertEqual(tier.env_tag({}), "")
        for bad in ("NOVALUE", "=x", "1A=x", "A B=x"):
            with self.assertRaises(SystemExit):
                tier.parse_env([bad])

    def test_tree_tag_tells_two_dirty_trees_apart(self):
        self.assertEqual(tier.tree_tag({"head": "abc", "tree": "f00"}),
                         "abc+f00")
        self.assertEqual(tier.tree_tag({"head": "abc", "tree": ""}), "abc")
        # A run recorded before the fingerprint existed keeps its old tag.
        self.assertEqual(tier.tree_tag({"head": "abc", "dirty": True}),
                         "abc +dirty")


class CostTest(unittest.TestCase):
    COST = "a_etalon 42 100.0\nb_etalon 3 10.0\nnever 0 0\n---\nc_test\n"

    def test_the_architecture_is_the_tree_s_not_the_host_s(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(tier.target_arch(d, "arm64"), "arm64")
            (Path(d) / "CMakeCache.txt").write_text(
                "CMAKE_OSX_ARCHITECTURES:STRING=x86_64\n")
            self.assertEqual(tier.target_arch(d, "arm64"), "x86_64")

    def test_cost_file(self):
        self.assertEqual(tier.parse_cost(self.COST),
                         {"a_etalon": 100.0, "b_etalon": 10.0})

    def test_a_serial_run_does_not_erase_the_means(self):
        before = "q605 103 8.62564\nplus 10 2.0\nnew 0 0\n---\nfailed\n"
        # What ctest -j1 wrote after q605 ran 55.61 s and `new` 4 s.
        after = "q605 104 0.534712\nplus 10 2.0\nnew 1 4\n---\nfailed\n"
        fixed = tier.repair_serial_cost(before, after)
        cost = tier.parse_cost(fixed)
        self.assertAlmostEqual(cost["q605"], (8.62564 * 103 + 55.61) / 104,
                               places=2)
        self.assertEqual((cost["plus"], cost["new"]), (2.0, 4.0))
        self.assertTrue(fixed.endswith("---\nfailed\n"))
        # A parallel run, which averaged correctly, is left alone.
        self.assertEqual(tier.repair_serial_cost(before, before), before)

    def test_slow_is_a_ratio_and_an_absolute_floor(self):
        cost = tier.parse_cost(self.COST)
        results = {"a_etalon": ("Passed", 350.0),    # x3.5: slow
                   "b_etalon": ("Passed", 35.0),     # x3.5 but +25 s: noise
                   "new_gate": ("Passed", 900.0)}    # no record: no claim
        self.assertEqual(tier.slow_gates(results, cost),
                         [("a_etalon", 350.0, 100.0)])
        # A red gate is reported red, not slow.
        results["a_etalon"] = ("Timeout", 350.0)
        self.assertEqual(tier.slow_gates(results, cost), [])

    def test_median_ratio_counts_only_gates_executed_in_both(self):
        a = {"x": ("executed", 100.0), "y": ("executed", 50.0),
             "z": ("executed", 10.0), "tiny": ("executed", 1.0),
             "red": ("failed", 10.0)}
        b = {"x": ("executed", 50.0), "y": ("executed", 10.0),
             "z": ("executed", 10.0), "tiny": ("executed", 9.0),
             "red": ("executed", 1.0)}
        self.assertEqual(tier.time_ratio(a, b), (0.5, 3))
        self.assertEqual(tier.time_ratio(a, {}), (None, 0))


class HostTest(unittest.TestCase):
    def test_a_quiet_host_warns_of_nothing(self):
        self.assertEqual(tier.host_warnings(
            {"threads": 10, "load1": 2.4, "mem_free_pct": 90,
             "disk_free_gib": 137.0, "backup_running": False, "busy": []}),
            [])
        self.assertEqual(tier.host_warnings({}), [])

    def test_the_busy_bar_is_the_bench_harness_bar(self):
        # tests/BenchHarness.h: 1-min load over threads / 4, 1.0 under 5.
        self.assertTrue(tier.host_warnings({"threads": 10, "load1": 2.6}))
        self.assertFalse(tier.host_warnings({"threads": 4, "load1": 0.9}))
        self.assertTrue(tier.host_warnings({"threads": 4, "load1": 1.1}))

    def test_each_cause_is_named(self):
        w = tier.host_warnings({"threads": 10, "load1": 0.5,
                                "backup_running": True,
                                "busy": [("mds_stores", 120.0)],
                                "mem_free_pct": 10, "disk_free_gib": 3.0})
        self.assertEqual(len(w), 4)
        self.assertIn("mds_stores", w[1])


def run(name, table, **over):
    r = {"name": name, "state": "finished", "head": "abc", "tree": "",
         "content": "", "label": ("m040", None), "env": {},
         "roster": sorted(table),
         "table": table, "busy": False}
    r.update(over)
    return r


class StabilityTest(unittest.TestCase):
    GREEN = {"a": ("executed", 100.0), "b": ("executed", 50.0)}

    def verdict(self, *runs):
        ok, lines = tier.stability(list(runs))
        return ok, "\n".join(lines)

    def test_two_identical_green_runs_are_stable(self):
        ok, text = self.verdict(run("r1", self.GREEN), run("r2", self.GREEN))
        self.assertTrue(ok, text)
        self.assertNotIn("NO ", text)

    def test_one_run_is_not_a_verdict(self):
        self.assertFalse(self.verdict(run("r1", self.GREEN))[0])

    def test_a_time_drift_is_named_and_does_not_refuse(self):
        slow = {"a": ("executed", 300.0), "b": ("executed", 50.0)}
        ok, text = self.verdict(run("r1", self.GREEN), run("r2", slow))
        self.assertTrue(ok, text)
        self.assertIn("TIME a: 100.0 s -> 300.0 s", text)

    def test_what_refuses(self):
        g = self.GREEN
        cases = {
            "verdict moved": run("r2", {"a": ("failed", 1.0), "b": g["b"]}),
            "same red twice is still red": None,
            "skipped in one run": run("r2", {"a": ("skipped", None),
                                             "b": g["b"]}),
            "other content": run("r2", g, content="bbb"),
            "never ran": run("r2", {"a": g["a"]}, roster=["a", "b"]),
            "unfinished": run("r2", g, state="stopped"),
            "other commit": run("r2", g, head="def"),
            "other dirty tree": run("r2", g, tree="f00"),
            "other label": run("r2", g, label=("m030", None)),
            "other engine": run("r2", g, env={"POM68K_CPU_ENGINE": "jit"}),
        }
        for what, second in cases.items():
            first = run("r1", g, content="aaa" if what == "other content"
                        else "")
            if second is None:
                red = {"a": ("failed", 1.0), "b": g["b"]}
                first, second = run("r1", red), run("r2", red)
            ok, text = self.verdict(first, second)
            self.assertFalse(ok, what)
            self.assertIn("NO ", text, what)

    def test_a_gate_skipped_in_every_run_is_named_outside_the_verdict(self):
        t = {"a": ("executed", 1.0), "cd": ("skipped", None)}
        ok, text = self.verdict(run("r1", t), run("r2", t))
        self.assertTrue(ok, text)
        self.assertIn("OUT  cd", text)

    def test_a_gate_disabled_in_every_run_is_outside_the_verdict(self):
        t = {"a": ("executed", 1.0), "held": ("disabled", 0.0)}
        ok, text = self.verdict(run("r1", t), run("r2", t))
        self.assertTrue(ok, text)
        self.assertIn("OUT  held: DISABLED", text)
        self.assertIn("1 executed, 0 soft-skipped, 0 failed, 1 disabled "
                      "(not run), 0 of 2 never ran", text)

    def test_a_commit_of_the_tested_tree_is_the_same_tree(self):
        g = self.GREEN
        ok, text = self.verdict(
            run("r1", g, head="abc", tree="f00", content="c0ffee"),
            run("r2", g, head="def", tree="", content="c0ffee"))
        self.assertTrue(ok, text)
        # Without a recorded content the names decide, and they differ.
        ok, _ = self.verdict(run("r1", g, head="abc", tree="f00"),
                             run("r2", g, head="def", tree=""))
        self.assertFalse(ok)

    def test_a_busy_host_marks_the_times_not_the_verdict(self):
        ok, text = self.verdict(run("r1", self.GREEN, busy=True),
                                run("r2", self.GREEN))
        self.assertTrue(ok)
        self.assertIn("HOST BUSY", text)


if __name__ == "__main__":
    unittest.main()
