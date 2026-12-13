"""Exercise the standalone compiler interface without running LLVM or a board."""
import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("standalone", ROOT / "compile.py")
compiler = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(compiler)


class CompilerTests(unittest.TestCase):
    def test_targets_use_the_measured_arguments_and_same_ir(self):
        manifest = json.loads((ROOT / "reproduction/freeze.json").read_text())
        recorded = {}
        for run in manifest["runs"]["full"]:
            meta = json.loads((ROOT / "results" / run / "run.json").read_text())
            recorded[meta["board"]] = meta["allocator_options"]
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "no output"
            for name, board in compiler.ALIASES.items():
                with self.subTest(target=name):
                    stream = io.StringIO()
                    with contextlib.redirect_stdout(stream), patch.object(subprocess, "run") as run:
                        status = compiler.main([name, "--dry-run", "--outdir", str(out)])
                    self.assertEqual(status, 0)
                    run.assert_not_called()
                    self.assertFalse(out.exists())
                    plan = json.loads(stream.getvalue())
                    self.assertEqual(plan["board"], board)
                    clang, greedy, flow = (plan["commands"][k] for k in ("clang", "greedy", "flow"))
                    self.assertEqual(clang[-1], greedy[-3])
                    self.assertEqual(greedy[-3], flow[-3])
                    self.assertIn("-regalloc=greedy", greedy)
                    self.assertIn("-regalloc=project-flow", flow)
                    self.assertEqual([s for s in flow if s.startswith("-flow-ra-")], recorded[board])
                    self.assertFalse(any(s.startswith("-flow-ra-") for s in greedy))
                    self.assertEqual(greedy[:greedy.index("-regalloc=greedy")],
                                     flow[:flow.index("-regalloc=project-flow")])
                    self.assertTrue(all("-O3" in args for args in (clang, greedy, flow)))
                    if board == "h533":
                        self.assertIn("thumbv8m.main-none-eabi", clang)
                        self.assertIn("-mfloat-abi=soft", clang)
                        self.assertIn("-mcpu=cortex-m33", flow)
                    else:
                        self.assertIn("riscv32-unknown-elf", clang)
                        self.assertIn("-march=rv32imac_zicsr_zifencei", clang)
                        self.assertIn("-target-abi=ilp32", flow)

    def test_only_flow_loads_the_plugin_and_paths_can_have_spaces(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp).resolve()
            source = work / "example file.c"
            source.write_text("int test(void) { return 0; }\n")
            out = work / "build output"
            plugin = ROOT / "reproduction/flow.dylib"
            plan = compiler.commands("h533", source, ROOT, ["-flow-ra-thumb16"],
                                     [work / "include dir"], ["COUNT=2"])
            self.assertIn(str(work / "include dir"), plan["clang"])
            self.assertIn("-DCOUNT=2", plan["clang"])
            seen = []

            def simulate(argv, *, cwd, env, check):
                self.assertTrue(check)
                seen.append(env.get("DYLD_INSERT_LIBRARIES"))
                self.assertNotIn("LD_PRELOAD", env)
                (cwd / argv[-1]).write_bytes(b"output")

            with patch.dict(os.environ, {"DYLD_INSERT_LIBRARIES": "other", "LD_PRELOAD": "other"}), \
                    patch.object(subprocess, "run", side_effect=simulate), \
                    contextlib.redirect_stdout(io.StringIO()):
                compiler.build(plan, out, plugin)
            self.assertEqual(seen, [None, None, str(plugin)])
            self.assertEqual({p.name for p in out.iterdir()}, {Path(args[-1]).name for args in plan.values()})

    def test_flow_failure_preserves_existing_products(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            plan = compiler.commands("c6", ROOT / "kernels/kernels.c", ROOT, [], [], [])
            for args in plan.values():
                (out / args[-1]).write_bytes(b"old")

            def fail_flow(argv, *, cwd, **options):
                if "-regalloc=project-flow" in argv:
                    raise subprocess.CalledProcessError(1, argv)
                (cwd / argv[-1]).write_bytes(b"partial")

            with patch.object(subprocess, "run", side_effect=fail_flow):
                with self.assertRaises(subprocess.CalledProcessError):
                    compiler.build(plan, out, ROOT / "reproduction/flow.dylib")
            self.assertEqual(len(list(out.iterdir())), 3)
            self.assertTrue(all(p.read_bytes() == b"old" for p in out.iterdir()))

    def test_invalid_input_and_unpaired_sdk_override_stop_early(self):
        for args in (["c6", "--llvm", str(ROOT)], ["h533", "--plugin", "other.dylib"],
                     ["h533", "missing.c"], ["c6", str(ROOT / "README.md")]):
            with self.subTest(args=args), contextlib.redirect_stderr(io.StringIO()), \
                    patch.object(subprocess, "run") as run:
                with self.assertRaises(SystemExit) as error:
                    compiler.main(args)
                self.assertEqual(error.exception.code, 2)
                run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
