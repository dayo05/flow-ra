"""One nonblocking probe lease across output directories, presets and checkouts."""
from contextlib import contextmanager
import fcntl
import os
from pathlib import Path
import sys
import subprocess


@contextmanager
def board_lock(label):
    board = next((name for name in ("h533", "c6") if label.startswith(name)), None)
    if board is None:
        raise ValueError(f"unknown board {label!r}")
    # Never remove/replace a lock inode. Closing the last descriptor releases it.
    path = Path("/tmp") / f"llvm-ra-{board}.lock"
    descriptor = os.open(path, os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600)
    try:
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print(f"{board} busy (board already in use)", file=sys.stderr)
            raise SystemExit(os.EX_TEMPFAIL) from None
        # Also catch a debugger someone started by hand. With an unknown config
        # there is no reliable way to assign its probe to one board.
        active = subprocess.run(["pgrep", "-x", "openocd"], capture_output=True, text=True)
        if active.returncode not in (0, 1):
            raise RuntimeError("could not check active OpenOCD sessions")
        if active.stdout.split():
            # macOS ps is setuid. pgrep can inspect argv without that privilege.
            other = "esp32c6-builtin[.]cfg" if board == "h533" else "st_nucleo_h5[.]cfg"
            known_other = subprocess.run(["pgrep", "-f", other], capture_output=True, text=True)
            if known_other.returncode not in (0, 1):
                raise RuntimeError("could not check active OpenOCD board")
            busy = set(active.stdout.split()) - set(known_other.stdout.split())
            if busy:
                print(f"{board} busy (OpenOCD pid {', '.join(sorted(busy))})", file=sys.stderr)
                raise SystemExit(os.EX_TEMPFAIL)
        yield descriptor
    finally:
        os.close(descriptor)


def process_lease(label):
    """Legacy capture functions loaded via runpy hold one lease until process exit."""
    import atexit
    if label not in _held:
        manager = board_lock(label)
        fd = manager.__enter__()
        _held[label] = fd
        atexit.register(manager.__exit__, None, None, None)
    return _held[label]


_held = {}
