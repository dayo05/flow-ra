"""Measure every built BEEBS image on a connected board, greedy vs flow.

Runs are serialized per board because each board is driven by one OpenOCD
process at a time. Results are flushed after every program so a long campaign
survives an interruption; `--resume` skips programs that already have a
complete record.
"""
from __future__ import annotations

import json
import os
import re
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
from campaign_status import CampaignStatus  # noqa: E402

ROOT = Path(os.environ.get("BEEBS_OUT", "/Users/dayo/RA/research/work/bench-extra/beebs-campaign"))
PUBLICATION = HERE.parent / "ra-publication"
DEBUG = PUBLICATION / "ra-mcu-nightly/esp32c6/openocd-esp32"

STARTS = {"h533": 0x20002000, "c6": 0x40810000}
# Short bodies measure the timer floor rather than the allocator. Calibrate a
# repeat count so the timed region is at least this long on both arms.
TARGET_MIN_CYCLES = int(os.environ.get("TARGET_MIN_CYCLES", "200000"))
# A few TACLeBench programs run for tens of seconds even once. The OpenOCD
# halt window is therefore a knob: raising it costs wall-clock only on the
# programs that need it.
C6_HALT = int(os.environ.get("C6_HALT", "15000"))
H533_HALT = int(os.environ.get("H533_HALT", "90000"))


def capture(board: str, folder: Path, run_id: int, quiet_ms: int,
            repeat: int = 1, *, lock_fd: int) -> list[int]:
    """Flash `folder/program.bin`, run it once, and read the cycle samples back."""
    meta = json.loads((folder / "manifest.json").read_text())
    halt_ms = H533_HALT if board.startswith("h533") else C6_HALT
    if meta.get("program") in ("epic", "pm", "mpeg2", "susan"):
        halt_ms = max(halt_ms, 90000)
    entry = meta.get("entry") or meta["origin"]
    readback = f"body-{run_id}.bin"
    raw = f"cycles-{run_id}.bin"
    script = folder / f"run-{run_id}.cfg"
    before_resume = "poll off\n" if quiet_ms else ""
    after_resume = f"sleep {int(quiet_ms)}\npoll on\n" if quiet_ms else ""
    # verify_image send a second full-image CRC pass; on the ESP32-C6 build of
    # OpenOCD that call faults (SIGSEGV) while comparing, so the C6 path relies
    # on the readback dump + SHA-256 check below instead.
    load = f"load_image program.bin {meta['origin']:#x} bin"
    if board.startswith("h533"):
        load += f"\nverify_image program.bin {meta['origin']:#x} bin"
    # Keep the stopped PC and report header when a workload exceeds the deadline.
    wait = f"""if {{[catch {{wait_halt {halt_ms}}} reason]}} {{
    halt
    reg pc
    mdw {meta['report']:#x} 4
    error "benchmark did not reach completion in {halt_ms} ms"
}}"""
    # After verify_image: the repeat count is written into the loaded image, so
    # it must not be part of the bytes compared against program.bin.
    # `.repeat` is a NOLOAD word, so SRAM holds an arbitrary value after reset.
    # It must be written on every run, including the repeat=1 probe, or a
    # leftover count makes even the calibration pass run for minutes.
    if meta.get("repeat") is not None:
        load += f"\nmww {meta['repeat']:#x} {repeat}"
    if board.startswith("h533"):
        command = ["openocd", "-f", "board/st_nucleo_h5.cfg"]
        extra = f"""adapter speed 1800
init
reset halt
{load}
mww {meta['report']:#x} 0
{before_resume}resume {entry:#x}
{after_resume}{wait}
dump_image {raw} {meta['report']:#x} {meta['report_size']}
reset run
"""
    else:
        command = [str(DEBUG / "bin/openocd"), "-s", str(DEBUG / "share/openocd/scripts"),
                   "-c", "set ESP_FLASH_SIZE 0", "-f", "board/esp32c6-builtin.cfg"]
        extra = f"""adapter speed 10000
init
reset halt
wait_halt 5000
{load}
dump_image {readback} {meta['origin']:#x} {meta['image_size']}
mww {meta['report']:#x} 0
bp {meta['stop']:#x} 4 hw
{before_resume}resume {entry:#x}
{after_resume}{wait}
dump_image {raw} {meta['report']:#x} {meta['report_size']}
rbp {meta['stop']:#x}
"""
    script.write_text("gdb_port disabled\ntcl_port disabled\ntelnet_port disabled\n" + extra + "shutdown\n")
    run = subprocess.run([*command, "-f", script], cwd=folder, capture_output=True,
                         text=True, pass_fds=(lock_fd,), timeout=max(105, halt_ms / 1000 * 1.5 + 30))
    log = re.sub(r"esp_usb_jtag: serial \([^)]+\)", "esp_usb_jtag: serial (redacted)",
                 run.stdout + run.stderr)
    (folder / f"run-{run_id}.log").write_text(log)
    if run.returncode:
        errors = [line for line in log.splitlines() if line.startswith("Error:")]
        raise RuntimeError(f"OpenOCD {folder.name} capture {run_id}: " + ("; ".join(errors[:2]) or f"exit {run.returncode}"))
    if board.startswith("c6"):
        import hashlib
        if hashlib.sha256((folder / readback).read_bytes()).hexdigest() != meta["sha256"]:
            raise ValueError("C6 SRAM readback mismatch")
    payload = (folder / raw).read_bytes()
    if len(payload) != 160:
        raise ValueError(f"expected 160 bytes from SRAM, got {len(payload)}")
    return list(struct.unpack("<40I", payload))


def compare(board: str, name: str, samples: list[dict]) -> dict:
    best: dict[str, int] = {}
    for sample in samples:
        if "cycles" not in sample:
            continue
        low = min(sample["cycles"])
        best[sample["mode"]] = min(best.get(sample["mode"], low), low)
    build = json.loads((ROOT / f"build-{board}.json").read_text()).get(name, {})
    row = {"program": name, "cycles": best,
           "code": {arm: build.get(arm, {}).get("code") for arm in ("greedy", "flow")}}
    by_mode: dict[str, set[int]] = {}
    for sample in samples:
        if sample.get("digests"):
            by_mode.setdefault(sample["mode"], set()).update(sample["digests"])
    if len(by_mode) == 2:
        left, right = by_mode["greedy"], by_mode["flow"]
        row["state_match"] = left == right
        if left != right:
            row["state_delta"] = [sorted(left), sorted(right)]
    if len(best) == 2 and best["greedy"]:
        row["delta_cycles"] = (best["flow"] - best["greedy"]) / best["greedy"] * 100
        gc, fc = row["code"]["greedy"], row["code"]["flow"]
        row["delta_code"] = (fc - gc) / gc * 100 if gc and fc else None
    return row


def main(lock_fd: int) -> None:
    board = sys.argv[1]
    only = sys.argv[2].split(",") if len(sys.argv) > 2 and sys.argv[2] else None
    quiet_ms = int(os.environ.get("QUIET_MS", "2200"))
    rounds = int(os.environ.get("ROUNDS", "2"))
    if "--quick" in sys.argv:
        rounds = 1
    root = ROOT / "images" / board
    raw = json.loads((ROOT / f"build-{board}.json").read_text())
    # TACLe keys are `group/name` in the status file but images are flat.
    build = {p: v for p, v in raw.items() if v.get("ok")}
    names = {p.split("/")[-1]: v for p, v in build.items()}
    # Programs that cannot run on a board are listed here with the reason so a
    # resumed campaign does not spend a 90-second wait_halt budget on each of
    # their four runs. They stay in the JSON as an explicit exclusion.
    SKIP = json.loads((ROOT / "skip.json").read_text()) if (ROOT / "skip.json").is_file() else {}
    if only:
        programs = only
    else:
        programs = [n for n in names if n not in SKIP]
    build = names
    out = ROOT / f"measure-{board}.json"
    results = json.loads(out.read_text()) if out.is_file() else {}
    status = CampaignStatus(ROOT, board, "measure", len(programs))

    def failed_run(mode: str, run: int, error: Exception) -> None:
        status.update(mode=mode, run=run, error=f"{type(error).__name__}: {error}")

    for index, name in enumerate(programs, 1):
        done = results.get(name, {})
        if done.get("cycles", {}).keys() >= {"greedy", "flow"} and not only:
            continue
        if not (root / name / "greedy" / "manifest.json").is_file():
            continue
        samples: list[dict] = []
        # Calibrate on the greedy arm first: one pass, then scale up so both
        # arms time a region well above the timer floor.
        repeat = 1
        try:
            probe = capture(board, root / name / "greedy", 1, 0, 1, lock_fd=lock_fd)
            low = min(probe[4:16])
            if low > 0:
                # Cap by the *measured* single-pass cost so a long benchmark
                # is never repeated into a timeout: the run must stay well
                # under the board's wait_halt budget.
                budget = max(1, TARGET_MIN_CYCLES // low)
                limit = 2000 if board.startswith("h533") else 400
                repeat = max(1, min(limit, budget))
        except Exception:
            repeat = 1
        sequence = ["greedy", "flow"] * rounds if rounds % 2 == 0 else ["greedy", "flow"]
        if rounds == 2:
            sequence = ["greedy", "flow", "flow", "greedy"]
        status.update(state="running", index=index, program=name, repeat=repeat,
                      mode=None, run=None, error=None)
        for run, mode in enumerate(sequence):
            status.update(mode=mode, run=run)
            folder = root / name / mode
            if not (folder / "manifest.json").is_file():
                samples.append({"mode": mode, "run": run, "failed": "build"})
                continue
            status.flash(folder)
            try:
                ticks = capture(board, folder, 10 + run, quiet_ms, repeat, lock_fd=lock_fd)
                magic, state, count, bad, *rest = ticks
                values, returns, digests = rest[:12], rest[12:24], rest[24:]
                assert magic == 0x52415055 and state == 2, (hex(magic), state, count)
                assert count == 12 and all(values), (count, values)
                # Full-state equivalence: two allocators must reach identical
                # global state, and each must be deterministic across samples.
                # A handful of programs (gsm_encode) leave address- or
                # time-dependent bytes in globals, so one arm is not
                # self-consistent across samples. That is a property of the
                # benchmark, not the allocator: the two arms still have to
                # agree with each other, which `compare()` checks, so the row
                # is kept and marked instead of discarded.
                deterministic = len(set(digests)) == 1
                samples.append({"mode": mode, "run": run, "repeat": repeat,
                                "cycles": values, "deterministic": deterministic,
                                "verify_failures": bad, "returns": returns,
                                "digests": digests})
                note = "" if bad == 0 else f" (verify failures {bad}/{count})"
                print(f"[{index}/{len(programs)}] {board} {name} {mode} {min(values)}{note}",
                      flush=True)
            except Exception as error:  # noqa: BLE001 - report and keep the campaign alive
                failed_run(mode, run, error)
                # A board that resets mid-campaign (USB brownout, oversized
                # image) must not abort the remaining programs; the record
                # simply stays incomplete so a later --resume retries it.
                samples.append({"mode": mode, "run": run,
                                "failed": f"{type(error).__name__}: {error}"})
                print(f"[{index}/{len(programs)}] {board} {name} {mode} FAIL {error}", flush=True)
        record = compare(board, name, samples) | {"samples": samples}
        if not record["cycles"]:
            record["excluded"] = SKIP.get(name, "no measurement")
        results[name] = record
        out.write_text(json.dumps(results, indent=1) + "\n")
        status.record(name, record)
    status.update(state="done", program=None, mode=None, run=None)


if __name__ == "__main__":
    raise SystemExit("Use ./ra eval <board> --suite beebs|tacle <program> from the RA root")
