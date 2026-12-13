"""Host tests for rtprobe and rtprobe_report.py. Run with `make test`."""
import json
import os
import platform
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BIN = ROOT / "build" / "host" / "rtprobe"
REPORT = ROOT / "tools" / "rtprobe_report.py"
IS_QNX = platform.system() == "QNX"


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, **kw)


class HistogramUnit(unittest.TestCase):
    def test_c_histogram(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "test_hist"
            cc = os.environ.get("CC", "cc")
            r = run(cc, "-std=c11", "-Wall", "-O1", "-o", exe,
                    ROOT / "tests" / "test_hist.c", ROOT / "src" / "rtp_hist.c", "-lm")
            self.assertEqual(r.returncode, 0, r.stderr)
            r = run(exe)
            self.assertEqual(r.returncode, 0, r.stderr)


class Probe(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not BIN.exists():
            raise unittest.SkipTest("build/host/rtprobe missing: run `make` first")

    def probe(self, *args):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / "r.json"
            r = run(BIN, *args, "-o", out, "-q")
            data = json.loads(out.read_text()) if out.exists() and out.stat().st_size else None
            return r, data

    def test_timer_and_pipe_results_are_consistent(self):
        r, data = self.probe("-t", "timer,pipe", "-n", "300", "-w", "10", "-i", "200", "-L", "unit")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(data["tool"], "rtprobe")
        self.assertEqual(data["label"], "unit")
        self.assertFalse(data["interrupted"])
        self.assertEqual([x["test"] for x in data["runs"]], ["timer", "pipe"])
        for run_ in data["runs"]:
            s = run_["stats"]
            self.assertEqual(s["samples"], 300)
            self.assertLessEqual(s["min_ns"], s["p50_ns"])
            self.assertLessEqual(s["p50_ns"], s["p99_ns"])
            self.assertLessEqual(s["p99_ns"], s["max_ns"])
            self.assertEqual(sum(c for _, c in run_["histogram"]["buckets"]), 300)
        self.assertEqual(data["runs"][0]["config"]["period_ns"], 200_000)

    def test_pipe_payload_size(self):
        r, data = self.probe("-t", "pipe", "-n", "50", "-s", "4096")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(data["runs"][0]["config"]["msg_bytes"], 4096)

    def test_load_threads_start_and_stop(self):
        r, data = self.probe("-t", "pipe", "-n", "200", "-l", "2")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(data["setup"]["load_threads"], 2)

    def test_memory_lock_does_not_break_threads(self):
        # Regression: with mlockall(MCL_FUTURE) and a small RLIMIT_MEMLOCK
        # (8 MB in many containers), default 8 MB thread stacks failed with EAGAIN.
        r, data = self.probe("-t", "pipe", "-n", "200", "-l", "2", "-m")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(data["runs"][0]["stats"]["samples"], 200)

    @unittest.skipIf(IS_QNX, "native IPC exists on QNX")
    def test_qnx_only_tests_are_reported_off_qnx(self):
        r, data = self.probe("-t", "msg", "-n", "10")
        self.assertEqual(r.returncode, 1)
        self.assertIn("needs QNX", r.stderr)
        self.assertEqual(data["runs"], [])

    def test_all_skips_unsupported_quietly(self):
        r, data = self.probe("-n", "50", "-i", "100")
        self.assertEqual(r.returncode, 0, r.stderr)
        names = [x["test"] for x in data["runs"]]
        self.assertIn("timer", names)
        self.assertIn("pipe", names)
        if IS_QNX:
            self.assertIn("msg", names)

    def test_bad_arguments(self):
        for args in (["-t", "nope"], ["-n", "0"], ["-n", "abc"], ["-s", "70000"], ["-p", "0"]):
            with self.subTest(args=args):
                self.assertEqual(run(BIN, *args).returncode, 2)


def fake_result(label, p99_ns, max_ns, overflow=0, test="timer"):
    return {
        "tool": "rtprobe", "version": "0.1.0", "label": label,
        "platform": {"os": "QNX", "release": "8.0.0", "machine": "aarch64le", "cpus": 4,
                     "clock": "ClockCycles", "tick_ns": 1000000},
        "setup": {"priority": 50, "priority_applied": True, "load_threads": 0},
        "runs": [{
            "test": test, "description": "d",
            "config": {"samples": 100, "warmup": 0, "period_ns": 1000000, "msg_bytes": 64},
            "stats": {"samples": 100, "min_ns": 1000, "max_ns": max_ns, "mean_ns": 2000.0,
                      "stddev_ns": 100.0, "p50_ns": 2000, "p90_ns": 3000, "p99_ns": p99_ns,
                      "p999_ns": max_ns, "p9999_ns": max_ns, "overflow": overflow},
            "histogram": {"bucket_ns": 1000, "nbuckets": 20,
                          "buckets": [[1, 90], [2, 9], [20 if overflow else 9, 1]]},
        }],
    }


class Report(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, data):
        p = self.dir / name
        p.write_text(json.dumps(data))
        return p

    def report(self, *args):
        return run(sys.executable, REPORT, *args)

    def test_budget_pass_and_fail(self):
        f = self.write("a.json", fake_result("pi5", p99_ns=8000, max_ns=10000))
        self.assertEqual(self.report(f, "--budget", "timer:p99=10").returncode, 0)
        r = self.report(f, "--budget", "timer:p99=5")
        self.assertEqual(r.returncode, 1)
        self.assertIn("FAIL pi5: timer:p99", r.stderr)

    def test_missing_test_fails_budget(self):
        f = self.write("a.json", fake_result("pi5", 8000, 10000))
        r = self.report(f, "--budget", "msg:p99=10")
        self.assertEqual(r.returncode, 1)
        self.assertIn("missing", r.stderr)

    def test_overflowed_quantile_uses_max(self):
        # 2% of samples overflowed, so p99 is only known to be above the range
        data = fake_result("pi5", 8000, 50000, overflow=2)
        f = self.write("a.json", data)
        r = self.report(f, "--budget", "timer:p99=20")
        self.assertEqual(r.returncode, 1)
        self.assertIn("50.00 us", r.stderr)

    def test_bad_input(self):
        good = self.write("a.json", fake_result("x", 1, 2))
        self.assertEqual(self.report(good, "--budget", "timer:p77=1").returncode, 2)
        self.assertEqual(self.report(good, "--budget", "garbage").returncode, 2)
        bad = self.dir / "b.json"
        bad.write_text('{"hello": 1}')
        self.assertEqual(self.report(bad).returncode, 2)
        self.assertEqual(self.report(self.dir / "nope.json").returncode, 2)

    def test_html_and_markdown(self):
        a = self.write("a.json", fake_result("idle", 3000, 9000))
        b = self.write("b.json", fake_result("<load>", 6000, 19000, overflow=1))
        out = self.dir / "r.html"
        r = self.report(a, b, "-o", out, "--markdown", "--budget", "timer:max=10")
        self.assertEqual(r.returncode, 1)
        page = out.read_text()
        self.assertTrue(page.startswith("<!DOCTYPE html>"))
        self.assertIn("&lt;load&gt;", page)        # labels are escaped
        self.assertNotIn("<load>", page)
        self.assertEqual(page.count("<svg"), 3)      # one CDF + two histograms
        self.assertIn("| idle | timer | 100 |", r.stdout)
        self.assertIn("**FAIL**", r.stdout)

    def test_real_probe_output_renders(self):
        sample = ROOT / "docs" / "sample" / "macos-idle.json"
        if not sample.exists():
            self.skipTest("no sample")
        out = self.dir / "s.html"
        self.assertEqual(self.report(sample, "-o", out).returncode, 0)
        self.assertIn("<svg", out.read_text())


if __name__ == "__main__":
    unittest.main()
