"""Move only loop-header basic blocks to a 32-byte fetch-block boundary.

Why this axis exists: on ESP32-C6 the instruction fetch is word/two-word
granular, so a hot loop that starts partway into a fetch block pays one extra
fetch word per iteration. Which phase a loop lands on is decided by link
layout, not by the allocator: `bubblesort` swings +10.40% / -9.42% from a
2-byte .text shift with byte-identical code, and a uniform 4-byte block align
is zero-sum across the corpus (15 programs better, 22 worse).

The fix is to align *only* loop headers, greedily and in address order: each
pad shifts only later code, so a header already on a block start stays there.
That is order-independent, unlike padding every block.
"""
from __future__ import annotations
import re, sys


def pad_loop_headers(text: str) -> tuple[str, int]:
    """Insert `.p2align 5` before every label LLVM marks as a loop header."""
    out, headers = [], 0
    for line in text.splitlines():
        if re.match(r"^\.[A-Za-z0-9_.$]+:\s*(#.*)?$", line) and "This Loop Header" in line:
            out.append("\t.p2align 5")
            headers += 1
        out.append(line)
    return "\n".join(out) + "\n", headers


if __name__ == "__main__":
    text = open(sys.argv[1]).read()
    padded, count = pad_loop_headers(text)
    open(sys.argv[2], "w").write(padded)
    print(f"loop_headers={count}")
