"""Regression tests for accepting only complete, correctly associated cycle reports."""
import contextlib
import io
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ra
import board_lock as locks
import ra_report as r
import protocol
import ra_progress as live


def capture(cycle=100, digest=7, failed=0):
    return struct.pack("<40I", 0x52415055, 2, 12, failed, *([cycle]*12), *([0]*12), *([digest]*12))


class MeasurementTests(unittest.TestCase):
    def test_reject_corrupt_or_missing_samples(self):
        for raw in (b"", capture()[:-4], capture(0), capture(failed=1)):
            with self.subTest(raw=raw[:16]), self.assertRaises(ValueError):
                r.sample(raw)
        with self.assertRaises(ValueError):
            r.arm_values([capture(), capture(digest=8)])

    def test_tacle_checks_exit_status_and_stateful_cases_require_ordered_replay(self):
        bad = bytearray(capture())
        struct.pack_into("<I", bad, 64, 1)
        with self.assertRaisesRegex(ValueError, "TACLe"):
            r.arm_values([bad, bad], "tacle", "fft")
        varied = bytearray(capture())
        struct.pack_into("<12I", varied, 112, *range(12))
        reverse = bytearray(varied)
        struct.pack_into("<12I", reverse, 112, *reversed(range(12)))
        for suite, name in (("beebs", "miniz"), ("tacle", "gsm_encode")):
            self.assertEqual(r.arm_values([varied, varied], suite, name)[0], 100)
            with self.assertRaises(ValueError):
                r.arm_values([varied, reverse], suite, name)
        with self.assertRaises(ValueError):
            r.arm_values([varied, varied], "beebs", "qsort")

    def test_stateful_cycles_compare_the_same_sample(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "miniz"
            folder.mkdir()
            rec = dict(validation=2, order=list(r.ORDER), repeat=1, greedy=[], flow=[])
            for i, mode in enumerate(r.ORDER, 10):
                data = bytearray(capture())
                ticks = [100, 80] if mode == "greedy" else [50, 95]
                struct.pack_into("<12I", data, 16, *(ticks + [110]*10))
                struct.pack_into("<12I", data, 112, *range(12))
                name = f"cycles-{i}.bin"
                (folder/name).write_bytes(data)
                rec[mode].append(dict(file=name, sha256=r.digest(data)))
            ra.save(folder/"captures.json", rec)
            result = r.case_result(folder, "beebs")
            self.assertEqual((result["greedy"], result["flow"]), (80, 95))

    def test_replay_detects_tampering_and_mislabeling(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            rec = dict(order=list(r.ORDER), repeat=1, greedy=[], flow=[])
            for i, mode in enumerate(r.ORDER, 10):
                raw = capture(80 if mode == "flow" else 100)
                name = f"cycles-{i}.bin"
                (folder/name).write_bytes(raw)
                rec[mode].append(dict(file=name, sha256=r.digest(raw)))
            ra.save(folder/"captures.json", rec)
            self.assertAlmostEqual(r.case_result(folder)["delta_pct"], -20)
            rec["greedy"], rec["flow"] = rec["flow"], rec["greedy"]
            ra.save(folder/"captures.json", rec)
            with self.assertRaises(ValueError):
                r.case_result(folder)
            rec["greedy"], rec["flow"] = rec["flow"], rec["greedy"]
            ra.save(folder/"captures.json", rec)
            (folder/"cycles-10.bin").write_bytes(capture(99))
            with self.assertRaises(ValueError):
                r.case_result(folder)

    def test_semantic_protocol_rejects_legacy_captures_and_changed_outputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            rec = dict(validation=3, order=list(r.ORDER), repeat=1, greedy=[], flow=[])
            for index, mode in enumerate(r.ORDER, 10):
                raw = bytearray(capture(90 if mode == "flow" else 100))
                with self.assertRaises(ValueError):
                    r.sample(raw, validation=3)
                struct.pack_into("<I", raw, 0, 0x52415056)
                filename = f"cycles-{index}.bin"
                (folder / filename).write_bytes(raw)
                rec[mode].append(dict(file=filename, sha256=r.digest(raw)))
            ra.save(folder / "captures.json", rec)
            self.assertAlmostEqual(r.case_result(folder)["delta_pct"], -10)
            for item in rec["flow"]:
                path = folder / item["file"]
                raw = bytearray(path.read_bytes())
                struct.pack_into("<12I", raw, 112, *([8] * 12))
                path.write_bytes(raw)
                item["sha256"] = r.digest(raw)
            ra.save(folder / "captures.json", rec)
            with self.assertRaisesRegex(ValueError, "disagree"):
                r.case_result(folder)

    def test_rankings_and_equal_weights(self):
        rows = [r.row(str(i), 100, v) for i,v in enumerate([50, 60, 70, 80, 100, 110, 140, 200])]
        s = r.summarize(rows)
        self.assertEqual([x["case"] for x in s["best"]], ["0","1","2"])
        self.assertEqual([x["case"] for x in s["worst"]], ["7","6","5"])
        self.assertAlmostEqual(s["mean_pct"], 1.25)
        self.assertEqual(r.summarize([])["count"], 0)

    def test_alias_and_second_process_share_probe(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Both processes use a test lock inode, even while a real board is in use.
            entry = """
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import ra, board_lock
directory = Path(sys.argv[2])
board_lock.Path = lambda _: directory
sys.argv = ["ra", "eval", "h533", "bs"]
ra.main()
"""
            idle = subprocess.CompletedProcess([], 1, stdout="")
            with patch.object(locks, "Path", return_value=Path(tmp)), patch.object(locks.subprocess, "run", return_value=idle):
                with locks.board_lock("h533tr"):
                    proc = subprocess.Popen([sys.executable, "-IB", "-c", entry, str(ra.TOOLS), tmp],
                                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                    _, stderr = proc.communicate(timeout=10)
                    self.assertEqual(proc.returncode, 75, stderr)

    def test_openocd_for_other_board_can_run_concurrently(self):
        active = subprocess.CompletedProcess([], 0, stdout="123\n")
        with tempfile.TemporaryDirectory() as tmp, patch.object(locks, "Path", return_value=Path(tmp)):
            with patch.object(locks.subprocess, "run", side_effect=[active, active]) as processes:
                with locks.board_lock("h533"):
                    pass
                self.assertEqual(processes.call_args.args[0], ["pgrep", "-f", "esp32c6-builtin[.]cfg"])
            unknown = subprocess.CompletedProcess([], 1, stdout="")
            with patch.object(locks.subprocess, "run", side_effect=[active, unknown]), \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as busy:
                with locks.board_lock("h533"):
                    self.fail("unidentified OpenOCD was allowed")
            self.assertEqual(busy.exception.code, 75)

    def test_protocol_drift_rejected(self):
        with patch.object(protocol, "fingerprints", return_value={}):
            with self.assertRaisesRegex(ValueError, "measurement protocol changed"):
                protocol.verify()

    def test_suite_compilers_use_exact_flow_options(self):
        import build_campaign as beebs
        import build_tacle as tacle
        import link_embench as embench

        calls = []
        def record(argv, **kwargs):
            args = list(map(str, argv))
            if Path(args[0]).name == "llc" and "-filetype=obj" in args:
                calls.append(args)
            return subprocess.CompletedProcess(argv, 0, stdout="", stderr="")

        with tempfile.TemporaryDirectory() as tmp, contextlib.ExitStack() as stack:
            work = Path(tmp)
            program = work / "src" / "probe"
            program.mkdir(parents=True)
            (program / "probe.c").touch()
            opts = ["-flow-ra-commit-gaps=false", "-flow-ra-riscv-fetch-cost=7"]
            stack.enter_context(patch.dict(os.environ, FLOW_PLUGIN="test-plugin"))
            stack.enter_context(patch.object(subprocess, "run", side_effect=record))
            stack.enter_context(patch.object(beebs, "program_dir", return_value=program))
            for module in (beebs, tacle):
                stack.enter_context(patch.object(module, "ROOT", work))
                stack.enter_context(patch.object(module.rb, "OUT", work))
                stack.enter_context(patch.object(module.rb, "link",
                                                return_value=dict(code_bytes=0, image_size=0, data_start=0)))
            stack.enter_context(patch.object(embench, "EMB", work))
            stack.enter_context(patch.object(embench, "OUT", work))
            stack.enter_context(patch.object(embench, "count_slots", return_value=(0, 0)))
            for build in (lambda: beebs.build_program("c6dy", "probe", flow_options=opts),
                          lambda: tacle.build_program("c6dy", "probe", program, flow_options=opts),
                          lambda: [embench.build("c6", "probe", mode, flow_options=opts) for mode in ra.MODES]):
                calls.clear()
                build()
                for arm, selector in (("flow", "-regalloc=project-flow"), ("greedy", "-regalloc=greedy")):
                    arm_calls = [c for c in calls if selector in c]
                    self.assertTrue(arm_calls)
                    for c in arm_calls:
                        flags = [v for v in c if v.startswith("-flow-ra-") and not v.startswith("-flow-ra-report=")]
                        self.assertEqual(flags, opts if arm == "flow" else [])

    def test_summary_selects_multiple_boards_and_reports_live_progress(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.ExitStack() as stack:
            results = Path(tmp)
            for board in ("c6", "h533", "avr"):
                folder = results / board
                folder.mkdir()
                stack.enter_context(live.run_marker(folder))
                ra.save(folder / "run.json", dict(
                    status="running", command="eval", board=board, suite="beebs", cases=["bs", "ud"],
                    driver="known", allocator_options=[], measurement={}, flow_options=[], llc_options=[],
                    errors={"bs": "build failed"}, progress=dict(
                        processed=1, case="ud", phase="측정", arm="flow", capture=1, captures=2, cached=True)))
            data = io.StringIO()
            stack.enter_context(patch.object(sys, "argv", ["ra", "summary", "--board", "H533", "c6",
                                                          "--arch", "h533", "--json"]))
            stack.enter_context(patch.object(ra, "RESULTS", results))
            stack.enter_context(patch.object(ra, "configure_env"))
            stack.enter_context(patch.object(protocol, "verify"))
            stack.enter_context(patch.object(r, "history", side_effect=lambda board: dict(arch=board)))
            with contextlib.redirect_stdout(data):
                ra.main()
            groups = json.loads(data.getvalue())
            self.assertEqual([g["arch"] for g in groups], ["h533", "c6", "h533", "c6"])
            for experiment in groups[2:]:
                self.assertEqual(experiment["count"], 0)
                self.assertEqual(experiment["excluded"], {"beebs/bs": "build failed"})
            for group in groups[:2]:
                item, = group["active_runs"]
                self.assertEqual((item["case"], item["processed"], item["total"], item["failed"]),
                                 ("ud", 1, 2, 1))
                self.assertTrue(item["cached"] and item["live"])

    def test_latest_experiments_are_limited_per_board_before_replay(self):
        root = Path("results")
        records = []
        for number, (board, driver, command, status) in enumerate([
            ("h533", "repeated", "eval", "complete"),
            ("c6", "old", "eval", "complete"),
            ("h533", "old", "eval", "complete"),
            ("c6", "second", "eval", "complete"),
            ("h533", "second", "eval", "complete"),
            ("c6", "latest", "eval", "complete"),
            ("h533", "repeated", "eval", "complete"),
            ("h533", "pending", "eval", "running"),
            ("c6", "failed", "eval", "partial"),
            ("c6", "built", "build", "complete"),
        ], start=1):
            path = root / f"run-{number:02d}" / "run.json"
            records.append((path, dict(board=board, driver=driver, suite="beebs", command=command, status=status,
                                       cases=[f"case-{number}"], errors={f"case-{number}": "invalid"} if status=="partial" else {},
                                       flow_options=[], allocator_options=[], llc_options=[], measurement={})))

        with patch.object(r, "case_result", side_effect=lambda p,suite: r.row(p.name, 100, 90)) as replay:
            groups = r.current_runs(root, None, records=records, limit_per_board=2)
        self.assertEqual([(g["arch"], g["driver"]) for g in groups],
                         [("h533", "repeated"), ("h533", "second"), ("c6", "failed"), ("c6", "latest")])
        self.assertEqual(groups[0]["sources"], ["run-01", "run-07"])
        self.assertEqual(groups[0]["count"], 2)
        self.assertEqual(groups[2]["excluded"], {"beebs/case-9": "invalid"})
        self.assertEqual({call.args[0].parent.name for call in replay.call_args_list},
                         {"run-01", "run-05", "run-06", "run-07"})

    def test_watch_advances_validated_cases_and_keeps_partial_results(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.ExitStack() as stack:
            root = Path(tmp)
            older, current = root / "01", root / "02"
            older.mkdir()
            current.mkdir()
            base = dict(command="eval", board="c6", suite="beebs", driver="same", allocator_options=[],
                        measurement={}, flow_options=[], llc_options=[])
            ra.save(older / "run.json", dict(base, status="complete", cases=["retry"]))
            state = dict(base, status="running", cases=["good", "retry", "later"],
                         progress=dict(processed=1, case="retry", phase="측정"))
            ra.save(current / "run.json", state)
            stack.enter_context(live.run_marker(current))
            stack.enter_context(patch.object(r, "history", return_value={"arch": "c6"}))
            def replay(folder, suite):
                self.assertIn(folder, (older/"retry", current/"good"))
                return r.row(folder.name, 100, 90)
            stack.enter_context(patch.object(r, "case_result", side_effect=replay))
            def advance(_):
                if state["progress"]["processed"] == 1:
                    state.update(errors={"retry": "failed validation"}, progress=dict(processed=2, case="later", phase="측정"))
                elif state["status"] == "running":
                    state.update(status="failed", error="storage full")
                else:
                    raise KeyboardInterrupt
                ra.save(current / "run.json", state)
            stack.enter_context(patch.object(live.time, "sleep", side_effect=advance))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                live.summary(root, ["c6"], 1, True)
            frames = [json.loads(line)[1] for line in output.getvalue().splitlines()]
            self.assertEqual([frame["count"] for frame in frames], [2, 1, 1])
            self.assertEqual([frame["status"] for frame in frames], ["running", "running", "failed"])
            self.assertEqual(frames[-1]["excluded"], {"beebs/retry": "failed validation"})
            report = r.read_run(current)
            self.assertEqual(report["count"], 1)
            self.assertEqual(set(report["excluded"]), {"retry", "later"})

    def test_summary_groups_different_options_under_one_board_heading(self):
        boards = ["h533", "c6"]
        def campaign(board):
            return dict(arch=board, unit="cycles/window", **r.summarize([]))

        def experiment(board, options, cycles):
            return dict(arch=board, driver="a" * 64, flow_options=options, llc_options=[], clang_options=[],
                        **r.summarize([r.row("suite/case", 100, cycles)]))

        experiments = [experiment("h533", [], 100), experiment("c6", [], 90),
                       experiment("h533", ["-flow-ra-price-call-survival=8"], 104)]
        output = io.StringIO()
        with tempfile.TemporaryDirectory() as tmp, patch.object(r, "history", side_effect=campaign), \
                patch.object(r, "current_runs", return_value=experiments), contextlib.redirect_stdout(output):
            live.summary(Path(tmp), boards, None, False)
        text = output.getvalue()
        self.assertEqual(text.count("H533  |"), 1)
        self.assertEqual(text.count("C6  |"), 1)
        h533, c6 = text.split("H533  |")[1].split("C6  |")
        self.assertIn("default options", h533)
        self.assertIn("-flow-ra-price-call-survival=8", h533)
        self.assertEqual(h533.count("suite/case"), 2)
        self.assertIn("+0.000%", h533)
        self.assertIn("+4.000%", h533)
        self.assertIn("-10.000%", c6)

    def test_interrupted_run_is_not_displayed_as_active(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            record = dict(status="running", board="c6", command="eval", suite="beebs", cases=["bs"])
            records = [(folder / "run.json", record)]
            self.assertIsNone(live.live_rows(records)[0]["live"])  # Old run format
            with live.run_marker(folder):
                self.assertTrue(live.live_rows(records)[0]["live"])
            self.assertEqual(live.live_rows(records), [])


if __name__ == "__main__":
    unittest.main()
