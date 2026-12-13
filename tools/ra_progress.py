"""Publish case progress and watch result files without taking a board lease."""
import argparse
import contextlib
from datetime import datetime
import fcntl
import io
import json
import math
import shutil
import sys
import time
import unicodedata

import ra_report as report


@contextlib.contextmanager
def run_marker(folder):
    # If a runner is killed, the kernel releases this per-run lock.
    with (folder / ".active").open("xb") as handle:
        fcntl.flock(handle, fcntl.LOCK_EX)
        yield


def still_running(folder):
    try:
        with (folder / ".active").open("rb") as handle:
            fcntl.flock(handle, fcntl.LOCK_SH | fcntl.LOCK_NB)
    except BlockingIOError:
        return True
    except FileNotFoundError:
        return None  # A run started by an older helper has no liveness marker.
    return False


def watch_interval(value):
    seconds = float(value)
    if not math.isfinite(seconds) or seconds <= 0:
        raise argparse.ArgumentTypeError("watch interval must be positive and finite")
    return seconds


def live_rows(records):
    active = []
    for path, state in records:
        if state["status"] != "running":
            continue
        alive = still_running(path.parent)
        if alive is False:
            continue
        item = dict(run=path.parent.name, command=state["command"], suite=state["suite"],
                    total=len(state["cases"]), failed=len(state.get("errors", {})), live=alive)
        item.update(state.get("progress", {}))
        active.append(item)
    return active


def display_progress(board, active):
    if not active:
        print(f"{board.upper()} · 진행 중인 실행 없음")
        return
    for item in active:
        label = f"{board.upper()} · {item['command']} · {item['suite']}"
        if item.get("case"):
            label += "/" + item["case"]
        if item["live"] is None:
            print(f"{label} · 이전 형식, 실행 상태 미확인 · {item['run']}")
            continue
        finished, total = item["processed"], item["total"]
        phase = item["phase"]
        if phase == "측정":
            phase += f" {item['arm']} {item['capture']}/{item['captures']}"
            if item["cached"]:
                phase += " (Greedy 재사용)"
        print(f"{label} · {phase} · 처리 {finished}/{total} ({100*finished/total:.0f}%)"
              f" · 실패 {item['failed']} · {item['run']}")


def terminal_frame(text, width, height):
    # TTY wrapping otherwise scrolls the live status off a narrow screen.
    lines = text.splitlines()
    visible = []
    for line in lines[:height]:
        cells = 0
        for i, char in enumerate(line):
            cells += 0 if unicodedata.combining(char) else 2 if unicodedata.east_asian_width(char) in "WF" else 1
            if cells > width:
                line = line[:i]
                break
        visible.append(line)
    return "\n".join(visible)


def summary(results, boards, watch, as_json):
    historical = {board: report.history(board) for board in boards}
    tty = watch is not None and not as_json and sys.stdout.isatty()
    try:
        if tty:
            print("\033[?1049h", end="", flush=True)
        while True:
            records = {board: [] for board in boards}
            for path in sorted(results.glob("*/run.json")):
                state = report.read_json(path)
                if state["board"] in records:
                    records[state["board"]].append((path, state))
            campaigns = [dict(historical[b], active_runs=live_rows(records[b])) for b in boards]
            active_ids = {item["run"] for group in campaigns for item in group["active_runs"] if item["live"]}
            experiments = report.current_runs(results, None, records=(item for b in boards for item in records[b]),
                                              limit_per_board=2, active_runs=active_ids)
            if as_json:
                print(json.dumps(campaigns + experiments, ensure_ascii=False, indent=2 if watch is None else None), flush=True)
            else:
                frame = io.StringIO()
                with contextlib.redirect_stdout(frame):
                    if watch is not None:
                        print(f"{datetime.now():%H:%M:%S} · {watch:g}초마다 갱신 · Ctrl-C 종료")
                    for group in campaigns:
                        display_progress(group["arch"], group["active_runs"])
                    for campaign in campaigns:
                        board = campaign["arch"]
                        print(f"\n{board.upper()}  |  {campaign['unit']}")
                        for experiment in experiments:
                            if experiment["arch"] == board:
                                report.display(experiment, within_board=True)
                        report.display(campaign, within_board=True)
                content = frame.getvalue()
                if tty:
                    # Keep progress at the top even when many historical cohorts exist.
                    size = shutil.get_terminal_size()
                    content = terminal_frame(content, size.columns, max(1, size.lines - 1))
                    print("\033[H\033[2J" + content, end="", flush=True)
                else:
                    print(content, end="", flush=True)
            if watch is None:
                break
            time.sleep(watch)
    except KeyboardInterrupt:
        if watch is None:
            raise
    finally:
        if tty:
            print("\033[?1049l", end="", flush=True)
