#!/usr/bin/env python3
"""Run the benchmark in melonDS and save its results as text.

    python3 bench/run_melonds.py /path/to/melonDS [results.txt]

The emulator must print the debug port on stdout (melonDS does). Its numbers
are only a baseline to compare a real console with (bench/compare.py): it
does not model the caches. With the melonds-ipc patch, the socket path is
taken from SIM_IPC_SOCKET.
"""

import os
import pty
import select
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read_some(fd):
    try:
        if select.select([fd], [], [], 0.5)[0]:
            return os.read(fd, 65536).decode(errors="replace")
    except OSError:  # the other end is closed
        time.sleep(0.1)
    return ""


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    rom = os.path.join(ROOT, "frietje3d-bench.nds")
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, "build", "bench_melonds.txt")
    env = dict(os.environ)
    env.setdefault("SIM_IPC_SOCKET", "/tmp/f3d_bench.sock")
    # A terminal, so that the emulator prints line by line.
    master, slave = pty.openpty()
    emu = subprocess.Popen([sys.argv[1], rom], stdout=slave, stderr=slave, env=env)
    os.close(slave)
    text = ""
    until = time.time() + 600
    try:
        while "BENCH|done" not in text and time.time() < until and emu.poll() is None:
            text += read_some(master)
        if "BENCH|done" not in text:
            last = [line for line in text.splitlines() if "BENCH|" in line][-1:]
            sys.exit(f"the benchmark did not finish, last result: {last}")
        if os.environ.get("KEEP_OPEN"):
            input("finished, press Enter to close melonDS ")
    finally:
        emu.terminate()
        while emu.poll() is None:  # it blocks on exit when nobody reads
            read_some(master)
    with open(out, "w") as f:
        f.write("# Frietje3D hardware benchmark, melonDS\n")
        for line in text.splitlines():
            if "BENCH|" in line:
                _, name, value = line[line.index("BENCH|"):].split("|", 2)
                f.write(f"{name:<20} {value}\n")
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
