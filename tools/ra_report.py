"""Read-only benchmark validation and reduction. All ratios are Flow / Greedy."""
import csv
import hashlib
import json
import math
import statistics
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ARCHES = ("h533", "c6", "avr", "arm64", "amd64")
ORDER = ("greedy", "flow", "flow", "greedy")
VALIDATION = 3
# Old ports either accessed an invalid object or failed to verify the actual output.
UNSAFE_OLD_BEEBS = {"qsort", "select", "qrduino", "miniz"}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read_json(path):
    return json.loads(path.read_text())


def sample(data, validation=None):
    if len(data) != 160:
        raise ValueError(f"expected 160 report bytes, got {len(data)}")
    magic, done, count, failed, *words = struct.unpack("<40I", data)
    versions = {0x52415055: "legacy", 0x52415056: "semantic"}
    expected = ("semantic" if validation >= 3 else "legacy") if validation is not None else None
    if (magic not in versions or (expected and versions[magic] != expected)
            or (done, count) != (2, 12) or not all(words[:12])):
        raise ValueError(f"invalid timer report magic={magic:#x} state={done} count={count} failed={failed}")
    if failed:
        raise ValueError(f"benchmark correctness check failed in {failed}/{count} samples (return {words[12]})")
    return words[:12], words[12:24], words[24:]


def arm_values(blocks, suite=None, name=None, validation=None):
    if len(blocks) != 2:
        raise ValueError("expected two validated captures per arm")
    parsed = [sample(block, validation) for block in blocks]
    sequences = [tuple(zip(returns, digests)) for _, returns, digests in parsed]
    if suite == "tacle" and any(value != 0 for seq in sequences for value, _ in seq):
        raise ValueError("TACLe main returned nonzero (benchmark correctness check)")
    # Only these stateful workloads have been audited for per-sample trajectories.
    # Require both independent captures and the opposing arm to match in order.
    stateful = (validation is None or validation < 3) and (suite, name) in {("tacle", "gsm_encode"), ("beebs", "miniz")}
    if sequences[0] != sequences[1] or (not stateful and len(set(sequences[0])) != 1):
        raise ValueError("inconsistent return value or state digest")
    return min(min(ticks) for ticks, _, _ in parsed), sequences[0]


def row(case, greedy, flow, *, ratio=None):
    if not all(math.isfinite(v) and v > 0 for v in (greedy, flow)):
        raise ValueError(f"{case}: invalid pair")
    ratio = flow / greedy if ratio is None else ratio
    if not math.isfinite(ratio) or ratio <= 0:
        raise ValueError(f"{case}: invalid ratio")
    return dict(case=case, greedy=greedy, flow=flow, delta_pct=(ratio-1)*100)


def checked_file(folder, record):
    data = (folder / record["file"]).read_bytes()
    if digest(data) != record["sha256"]:
        raise ValueError(f"{folder.name}: raw measurement hash mismatch")
    return data


def case_result(folder, suite=None):
    rec = read_json(folder / "captures.json")
    metadata = folder / "images.json"
    if rec.get("validation", 1) < 3 and metadata.is_file():
        images = read_json(metadata)
        if any("benchmark" in image for image in images.values()):
            raise ValueError("image layout and capture protocol are from different helper versions; remeasure")
    if suite == "beebs" and folder.name in UNSAFE_OLD_BEEBS and rec.get("validation", 1) < 2:
        raise ValueError("previous BEEBS port has no trustworthy correctness result; remeasure with the repaired port")
    if suite == "tacle" and folder.name == "gsm_encode" and rec.get("validation", 1) < 3:
        raise ValueError("historical GSM port read past the sample buffer; remeasure")
    if rec["order"] != list(ORDER) or rec["repeat"] < 1:
        raise ValueError(f"{folder.name}: invalid measurement protocol")
    arms, blocks = {}, {}
    for mode in ("greedy", "flow"):
        expected = [f"cycles-{i}.bin" for i, m in enumerate(ORDER, 10) if m == mode]
        if [f["file"] for f in rec[mode]] != expected:
            raise ValueError(f"{folder.name}: wrong capture order for {mode}")
        try:
            blocks[mode] = [checked_file(folder, f) for f in rec[mode]]
            arms[mode] = arm_values(blocks[mode], suite, folder.name, rec.get("validation", 1))
        except ValueError as error:
            raise ValueError(f"{mode}: {error}") from error
    if arms["greedy"][1] != arms["flow"][1]:
        raise ValueError(f"{folder.name}: Flow and Greedy disagree")
    if len(set(arms["greedy"][1])) > 1:
        # Compare the same position in the repeatable state sequence on both arms.
        ticks = {mode: [min(pair) for pair in zip(*(sample(block)[0] for block in captures))]
                 for mode, captures in blocks.items()}
        pos = min(range(len(ticks["greedy"])), key=ticks["greedy"].__getitem__)
        return row(folder.name, ticks["greedy"][pos], ticks["flow"][pos])
    return row(folder.name, arms["greedy"][0], arms["flow"][0])


def summarize(rows):
    if not rows:
        return {"count": 0, "best": [], "worst": []}
    measured = [r for r in rows if r["greedy"] is not None]
    ordered = sorted(rows, key=lambda r: (r["delta_pct"], r["case"]))
    return dict(count=len(rows), measured=len(measured), greedy_mean=statistics.mean(r["greedy"] for r in measured) if measured else None,
                flow_mean=statistics.mean(r["flow"] for r in measured) if measured else None,
                mean_pct=statistics.mean(r["delta_pct"] for r in rows),
                geo_pct=100*math.expm1(statistics.mean(math.log1p(r["delta_pct"]/100) for r in rows)),
                best=[r for r in ordered if r["delta_pct"] < 0][:3],
                worst=sorted(rows, key=lambda r: (-r["delta_pct"], r["case"]))[:3])


def finished_cases(run):
    if run["status"] in ("complete", "partial"):
        return run["cases"]
    return run["cases"][:run.get("progress", {}).get("processed", 0)]


def read_run(folder):
    run = read_json(folder / "run.json")
    if run["command"] != "eval" or run["status"] not in ("complete", "partial", "failed"):
        raise ValueError(f"{folder.name}: {run['status']} ({run.get('error',run['command'])})")
    finished = finished_cases(run)
    if run["status"] == "failed" and not finished:
        raise ValueError(f"{folder.name}: {run.get('error', 'failed')}")
    failed = dict(run.get("errors", {}))
    for name in run["cases"][len(finished):]:
        failed.setdefault(name, f"실행 중단 · {run.get('error', 'failed')}")
    rows = []
    for name in finished:
        if name not in failed:
            try:
                rows.append(case_result(folder / name, run["suite"]))
            except (ValueError, OSError, KeyError) as error:
                failed[name] = str(error)
    return {"arch": run["board"], "unit": "cycles/window", "source": str(folder),
            "status": run["status"], "error": run.get("error"), "rows": rows, "excluded": failed, **summarize(rows)}


def history(arch):
    base = ROOT / "research/work/bench-extra"
    rows, sources, excluded = [], [], []
    unit = "cycles/window"
    if arch in ("h533", "c6"):
        preset = {"h533": "h533tr", "c6": "c6dy"}[arch]
        for suite, folder, label in (("beebs", preset, preset), ("tacle", f"tacle-ship-{arch}", preset),
                                    ("embench", f"emb-ship-{arch}", arch)):
            p = base / folder / f"measure-{label}.json"
            if not p.exists():
                excluded.append(f"{suite} (no measurements)")
                continue
            sources.append(str(p.relative_to(ROOT)))
            for name, record in read_json(p).items():
                case = f"{suite}/{name}"
                try:
                    if suite == "tacle" and name == "gsm_encode":
                        raise ValueError("historical GSM port read past the sample buffer")
                    if suite == "beebs" and name in UNSAFE_OLD_BEEBS:
                        raise ValueError("historical run used the uncorrected BEEBS port")
                    # Historical Embench JSON dropped digests. Prefer its actual SRAM dumps.
                    sub = base / folder
                    image = (sub / arch if suite == "embench" else sub / "images" / preset) / name
                    arms = {}
                    samples = record["samples"]
                    if [s["mode"] for s in samples] != list(ORDER) or len({s.get("repeat") for s in samples}) != 1:
                        raise ValueError("incomplete measurement sequence")
                    for mode in ("greedy", "flow"):
                        blocks = [(image / mode / f"cycles-{10+i}.bin").read_bytes()
                                  for i, val in enumerate(samples) if val["mode"] == mode]
                        arms[mode] = arm_values(blocks, suite)
                        if arms[mode][0] != record["cycles"][mode]:
                            raise ValueError("summary/raw mismatch")
                    if arms["greedy"][1] != arms["flow"][1]:
                        raise ValueError("state mismatch")
                    rows.append(row(case, arms["greedy"][0], arms["flow"][0]))
                except (KeyError, ValueError, OSError) as e:
                    excluded.append(f"{case} ({e})")
    elif arch == "avr":
        unit = "cycles/call"
        p = ROOT / "research/professor-review/first-review/remeasure-2026-12-06/kernels-remeasured.csv"
        sources.append(str(p.relative_to(ROOT)))
        with p.open() as f:
            for r in csv.DictReader(f):
                rows.append(row("seven/" + r["kernel"], int(r["uno_greedy"]), int(r["uno_flow"])))
        p = ROOT / "research/professor-review/first-review/uno-pbqp.json"
        sources.append(str(p.relative_to(ROOT)))
        extra = read_json(p)
        if not extra["stable"]:
            raise ValueError("unstable AVR Timer1 data")
        for name in extra["checksums"]:
            rows.append(row("kernels/" + name, extra["cycles"]["greedy"][name], extra["cycles"]["flow"][name]))
    else:
        unit = "ns/call (cycle counter unavailable)"
        p = base / ("arm64-real/measure-apple-m1.json" if arch == "arm64" else "amd64-real/measure-linux-amd64.json")
        sources.append(str(p.relative_to(ROOT)))
        for name, r in read_json(p).items():
            if r.get("identical") is True and r.get("delta") == 0:
                rows.append(dict(case=name, greedy=None, flow=None, delta_pct=0.0))
                continue
            if not r.get("samples") or not r.get("panel_ratios") or not r.get("reps"):
                excluded.append(name)
                continue
            times = [statistics.median(s[m] for s in r["samples"])/r["reps"] for m in ("greedy","flow")]
            rows.append(row(name, *times, ratio=statistics.median(r["panel_ratios"])))
    return dict(arch=arch, unit=unit, sources=sources, excluded=excluded, **summarize(rows))


def display(s, *, within_board=False):
    count = f"{s['count']} {'case' if s['count'] == 1 else 'cases'}"
    if within_board:
        label = "기준 캠페인"
        if s.get("driver"):
            opts = [*s["flow_options"], *s["llc_options"], *s["clang_options"]]
            label = f"실험  |  {' '.join(opts) or 'default options'}  |  driver {s['driver'][:12]}"
        if s.get("status") == "running":
            label += "  |  집계 중"
        elif s.get("status") == "failed":
            label += "  |  실행 중단"
        if s.get("driver") and s.get("excluded"):
            count += f"  |  제외 {len(s['excluded'])}"
        print(f"  {label}  |  {count}")
    else:
        print(f"\n{s['arch'].upper()}  |  {s['unit']}  |  {count}")
    if within_board and s.get("driver") and s.get("sources"):
        sources = s["sources"]
        suffix = f" 외 {len(sources) - 1}건" if len(sources) > 1 else ""
        print(f"    {sources[-1]}{suffix}")
    elif s.get("sources"):
        print("  " + ", ".join(s["sources"]))
    if s.get("excluded") and not (within_board and s.get("driver")):
        print(f"  excluded/unmeasured: {len(s['excluded'])} (details in --json)")
        if isinstance(s["excluded"], dict):
            for name, reason in s["excluded"].items():
                print(f"    {name}: {reason}")
    if not s["count"]:
        return
    def fmt(value):
        return "—" if value is None else f"{value:,.3f}"

    def display_case(r):
        print(f"    {r['case']:32} {fmt(r['greedy']):>13} → {fmt(r['flow']):>13}   {r['delta_pct']:+8.3f}%")

    if within_board and s.get("driver") and s["count"] == 1:
        display_case(s["worst"][0])
        return
    print(f"  measured {s['measured']}  |  mean Greedy {fmt(s['greedy_mean'])} → Flow {fmt(s['flow_mean'])}"
          f"  |  mean change {s['mean_pct']:+.3f}%  |  geometric {s['geo_pct']:+.3f}%")
    for label, items in (("Top improvements", s["best"]), ("Worst changes", s["worst"])):
        print(f"  {label}")
        if not items:
            print("    none")
        for r in items:
            display_case(r)


def current_runs(results, arch, *, records=None, limit_per_board=None, active_runs=()):
    """Group measurements by configuration and replay the latest finished attempt per case."""
    by_board = {}
    if records is None:
        records = ((p, read_json(p)) for p in sorted(results.glob("*/run.json")))
    for p, info in records:
        if info["command"] != "eval" or (arch and info["board"] != arch):
            continue
        status = info.get("status")
        if status not in ("complete", "partial", "failed") and not (status == "running" and p.parent.name in active_runs):
            continue
        # A processed case has finished validation even if the run subsequently stopped.
        finished = finished_cases(info)
        if not finished:
            continue
        key = (info["driver"], tuple(info["allocator_options"]), tuple(info["llc_options"]), tuple(info.get("clang_options", [])),
               json.dumps(info["measurement"], sort_keys=True))
        groups = by_board.setdefault(info["board"], {})
        groups.setdefault(key, []).append((p.parent, info, finished))

    experiments = []
    for board, groups in by_board.items():
        newest = sorted(groups.values(), key=lambda runs: runs[-1][0].name, reverse=True)
        for runs in newest[:limit_per_board]:
            cases = {}
            for folder, info, finished in runs:
                for name in finished:
                    cases[f"{info['suite']}/{name}"] = (folder / name, info.get("errors", {}).get(name))
            rows, excluded = [], {}
            for name, (folder, error) in cases.items():
                if error is None:
                    try:
                        rows.append(dict(case_result(folder, name.split("/", 1)[0]), case=name))
                    except (ValueError, OSError, KeyError) as invalid:
                        excluded[name] = str(invalid)
                else:
                    excluded[name] = error
            latest = runs[-1][1]
            experiments.append(dict(arch=board, driver=latest["driver"], sources=[folder.name for folder, _, _ in runs],
                                    unit="cycles/window", status=latest["status"], excluded=excluded, flow_options=latest["flow_options"],
                                    allocator_options=tuple(latest["allocator_options"]), llc_options=tuple(latest["llc_options"]),
                                    clang_options=tuple(latest.get("clang_options", [])), **summarize(rows)))
    return experiments
