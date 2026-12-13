"""Detect unintended edits to measurement code or benchmark inputs before evaluation."""
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CORPUS = ROOT / "research/work/corpus"
PUB = ROOT / "research/work/ra-publication"
STAMP = ROOT / "tools/protocol.json"


def fingerprints():
    individual = [
        ROOT / "ra", *(ROOT / "tools" / name for name in ("ra.py", "ra_report.py", "ra_progress.py", "protocol.py")),
        *(CORPUS / name for name in ("board_lock.py", "measure_campaign.py", "build_campaign.py",
                                      "build_tacle.py", "link_embench.py")),
        PUB / "embedded/h533-start.S", PUB / "embedded/memory.c", PUB / "expanded-mcu/rv32-runtime/libc.a",
        CORPUS / "beebs/configure.ac"
    ]
    values = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in individual}
    for folder in (CORPUS/"adapter", CORPUS/"beebs/include", CORPUS/"beebs/src", CORPUS/"coremark/src",
                   CORPUS/"tacle/bench", PUB/"embench-iot/src", PUB/"embench-iot/support"):
        h = hashlib.sha256()
        for p in sorted(folder.rglob("*")):
            if p.is_file() and p.name != ".DS_Store" and "__pycache__" not in p.parts:
                h.update(str(p.relative_to(folder)).encode() + b"\0" + hashlib.sha256(p.read_bytes()).digest())
        values[str(folder.relative_to(ROOT))] = h.hexdigest()
    return values


def verify():
    expected = json.loads(STAMP.read_text())
    actual = fingerprints()
    changed = sorted(k for k in expected.keys() | actual.keys() if expected.get(k) != actual.get(k))
    if changed:
        raise ValueError("measurement protocol changed: " + ", ".join(changed))
    return hashlib.sha256(STAMP.read_bytes()).hexdigest()


def measurement_revision(source_hash):
    """Keep validated Greedy samples across revisions with identical Greedy measurement."""
    if source_hash in {
        "b4c754416ba0250b098541a55aebd9dfdf0386c1200e5284e4dce4a0a48ea74e",
        "a312c7cea360f85e20874cdb7f9e8ed7678a58ef886ebd17d8a3e9895b0394f3",
        "f7818387c6fd7a3a9c0c72c668f52d95e57345b17b3e3a4acd4bb718a035f7da",  # Flow option selection only
        "a51520abcace42d41a0c6195400b60513e0bddd2026c468bcc632fb029c80c64",  # Summary display only
        "8eb8a88c9ccd8c68e4b8f77a80cc8ce979a306178400ef7c3358d384d75d188b",  # Live and partially completed summary rows only
        "5ea4c463774f01a0615f55f8200b7d2533c24a6f2273de0062a6232e78618c2e",  # Summary and reporting of interrupted runs only
    }:
        return "27e05b41e85cd6b0bfe1faeb5f7d0e91f4003d9b5d85fe315e5b450618ec59ef"
    return source_hash
