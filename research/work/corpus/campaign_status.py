"""Write a machine-readable heartbeat for a running measurement campaign.

`measure_campaign.py` owns a board exclusively, so the only safe way to watch it
from another terminal is to read a file it publishes. Every update is a
write-then-rename so a reader never sees half a JSON object.

Layout (`$BEEBS_OUT/status-<board>.json`):

    board, pid, state ("starting"|"running"|"idle"|"done"|"crashed")
    updated (epoch seconds), started, phase
    index, total, program, mode, repeat, run
    flashed: {program, mode, sha256, code_bytes, origin, image_size}
    last: {program, delta_cycles, delta_code, cycles, code}
    recent: last N completed rows, newest first
    totals: {done, measured, wins, losses, same}
"""
from __future__ import annotations

import json
import os
import time
from pathlib import Path


class CampaignStatus:
    def __init__(self, root: Path, board: str, phase: str, total: int):
        self.path = Path(root) / f"status-{board}.json"
        self.data = {
            "board": board,
            "pid": os.getpid(),
            "state": "starting",
            "phase": phase,
            "started": time.time(),
            "updated": time.time(),
            "index": 0,
            "total": total,
            "program": None,
            "mode": None,
            "repeat": None,
            "run": None,
            "flashed": None,
            "last": None,
            "recent": [],
            "totals": {"done": 0, "measured": 0, "wins": 0, "losses": 0, "same": 0},
        }
        self.flush()

    def update(self, **fields) -> None:
        self.data.update(fields)
        self.data["updated"] = time.time()
        self.flush()

    def flash(self, folder: Path) -> None:
        """Record which image is about to be written to the board."""
        try:
            meta = json.loads((folder / "manifest.json").read_text())
        except (OSError, ValueError):
            return
        self.data["flashed"] = {
            "program": meta.get("program"),
            "mode": meta.get("mode"),
            "sha256": meta.get("sha256"),
            "code_bytes": meta.get("code_bytes"),
            "image_size": meta.get("image_size"),
            "origin": meta.get("origin"),
        }
        self.data["updated"] = time.time()
        self.flush()

    def record(self, name: str, row: dict) -> None:
        delta = row.get("delta_cycles")
        entry = {
            "program": name,
            "delta_cycles": delta,
            "delta_code": row.get("delta_code"),
            "cycles": row.get("cycles"),
            "code": row.get("code"),
            "at": time.time(),
        }
        self.data["last"] = entry
        self.data["recent"] = ([entry] + self.data["recent"])[:12]
        totals = self.data["totals"]
        totals["done"] += 1
        if delta is not None:
            totals["measured"] += 1
            totals["wins" if delta < 0 else "losses" if delta > 0 else "same"] += 1
        self.data["updated"] = time.time()
        self.flush()

    def flush(self) -> None:
        tmp = self.path.with_suffix(".json.tmp")
        try:
            tmp.write_text(json.dumps(self.data, indent=1) + "\n")
            os.replace(tmp, self.path)
        except OSError:
            pass
