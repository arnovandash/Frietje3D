#!/usr/bin/env python3
"""Frietje3D smoke test, driven through the melonDS agent IPC.

Needs a melonDS build with the melonds-ipc patch, the software renderer
selected, and frietje3d.nds loaded (or pass --launch to start one).

Sequence
  1. reset, pause, step BOOT frames, screenshot baseline.png
  2. hold a D-pad button, step MOVE frames, screenshot moved.png
  3. assert the top-screen images differ, the telemetry block in main RAM
     advanced exactly as the fixed 30 Hz timestep predicts, and the ARM9
     registers look sane
  4. drag the stylus and assert the camera yaw followed it

Exit status: 0 all checks passed, 1 a check failed, 2 could not run
(no emulator, no IPC client, bad arguments).

Standard library only.
"""

import argparse
import json
import os
import socket
import struct
import subprocess
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

DEFAULT_IPC_CTL = os.environ.get(
    "F3D_IPC_CTL", os.path.join(os.path.dirname(ROOT), "melonds-ipc", "ipc_ctl.py"))
DEFAULT_SOCKET = os.environ.get("SIM_IPC_SOCKET", "/tmp/sim_ipc.sock")

# Mirrors src/core/telemetry.h (all fields are 32-bit little-endian words).
TELEMETRY_MAGIC = b"F3TL"
TELEMETRY_VERSION = 2
TELEMETRY_FIELDS = (
    "magic", "version", "frame", "vblanks", "yaw", "pitch", "cube_angle",
    "polys_submitted", "verts_submitted", "gx_polys", "gx_verts", "dl_words",
    "perm_used", "perm_capacity", "staging_used", "staging_capacity",
    "frame_peak", "frame_capacity", "arena_overflows", "keys", "overruns",
    "polys_dropped", "lines_late",
)
TELEMETRY_SIZE = 4 * len(TELEMETRY_FIELDS)
TELEMETRY_SYMBOL = "f3d_telemetry"

# Mirrors src/app/main.c.
VBLANKS_PER_TICK = 2
DPAD_YAW_STEP = 0x0100
DPAD_PITCH_STEP = 0x00C0
TOUCH_ANGLE_PER_PIXEL = 0x0080
PITCH_MIN, PITCH_MAX = -0x0800, 0x3800
BUTTON_EFFECT = {  # button -> (libnds KEY bit, yaw step, pitch step)
    "right": (1 << 4, DPAD_YAW_STEP, 0),
    "left": (1 << 5, -DPAD_YAW_STEP, 0),
    "up": (1 << 6, 0, DPAD_PITCH_STEP),
    "down": (1 << 7, 0, -DPAD_PITCH_STEP),
}

MAIN_RAM = (0x02000000, 0x02400000)
SCREEN_W, SCREEN_H = 256, 192


class Unavailable(Exception):
    """The test could not run at all (exit status 2)."""


class Ipc:
    """Thin wrapper around the ipc_ctl.py command-line client."""

    def __init__(self, ipc_ctl, socket_path, timeout):
        if not os.path.isfile(ipc_ctl):
            raise Unavailable(f"IPC client not found: {ipc_ctl} (set --ipc-ctl or F3D_IPC_CTL)")
        self.base = [sys.executable, ipc_ctl, "--socket", socket_path,
                     "--timeout", str(timeout), "--json"]
        self.timeout = timeout

    def call(self, *args):
        try:
            proc = subprocess.run(self.base + [str(a) for a in args], capture_output=True,
                                  text=True, timeout=self.timeout + 10)
        except subprocess.TimeoutExpired:
            raise Unavailable(f"ipc_ctl {' '.join(map(str, args))}: timed out")
        if proc.returncode == 2:
            raise Unavailable(f"cannot reach the emulator: {proc.stderr.strip() or proc.stdout.strip()}")
        try:
            reply = json.loads(proc.stdout)
        except ValueError:
            raise Unavailable(f"ipc_ctl {args[0]}: unexpected output: "
                              f"{(proc.stdout or proc.stderr).strip()[:200]}")
        if not reply.get("ok"):
            raise Unavailable(f"ipc_ctl {args[0]}: {reply.get('error', 'failed')}")
        return reply

    def read_mem(self, addr, size):
        return bytes.fromhex(self.call("read-mem", hex(addr), size)["hex"])


def elf_symbol(path, name):
    """Address of a symbol in a 32-bit little-endian ELF, or None."""
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError:
        return None
    if data[:6] != b"\x7fELF\x01\x01":
        return None
    shoff, = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    sections = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
    for sec in sections:
        sh_type, offset, size, link, entsize = sec[1], sec[4], sec[5], sec[6], sec[9]
        if sh_type != 2 or entsize == 0 or link >= len(sections):  # SHT_SYMTAB
            continue
        str_off = sections[link][4]
        for pos in range(offset, offset + size, entsize):
            st_name, st_value = struct.unpack_from("<II", data, pos)
            end = data.find(b"\0", str_off + st_name)
            if data[str_off + st_name:end] == name.encode():
                return st_value
    return None


def valid_telemetry(blob):
    return (len(blob) >= 8 and blob[:4] == TELEMETRY_MAGIC and
            struct.unpack_from("<I", blob, 4)[0] == TELEMETRY_VERSION)


def find_telemetry(ipc, elf_path):
    """Locate the telemetry block: ELF symbol first, RAM scan as fallback."""
    addr = elf_symbol(elf_path, TELEMETRY_SYMBOL) if elf_path else None
    if addr is not None and valid_telemetry(ipc.read_mem(addr, 8)):
        return addr, "ELF symbol"
    chunk = 0x10000
    for base in range(MAIN_RAM[0], MAIN_RAM[1], chunk):
        data = ipc.read_mem(base, chunk)
        pos = data.find(TELEMETRY_MAGIC)
        while pos != -1:
            if pos % 4 == 0 and valid_telemetry(data[pos:pos + 8]):
                return base + pos, "RAM scan"
            pos = data.find(TELEMETRY_MAGIC, pos + 1)
    return None, None


def read_telemetry(ipc, addr):
    words = struct.unpack(f"<{len(TELEMETRY_FIELDS)}I", ipc.read_mem(addr, TELEMETRY_SIZE))
    t = dict(zip(TELEMETRY_FIELDS, words))
    t["pitch"] = struct.unpack("<i", struct.pack("<I", t["pitch"]))[0]
    return t


def decode_png(path):
    """Minimal PNG reader: 8-bit RGB / RGBA / grey, no interlace.

    Returns (width, height, channels, bytes) with the filters removed.
    """
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG file")
    pos, idat, header = 8, bytearray(), None
    while pos + 8 <= len(data):
        length, kind = struct.unpack_from(">I4s", data, pos)
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
        pos += 12 + length
    if header is None:
        raise ValueError(f"{path}: no IHDR chunk")
    width, height, depth, colour, _, _, interlace = header
    channels = {0: 1, 2: 3, 6: 4}.get(colour)
    if depth != 8 or channels is None or interlace:
        raise ValueError(f"{path}: unsupported PNG variant (depth {depth}, colour {colour})")
    raw = zlib.decompress(bytes(idat))
    stride = width * channels
    out = bytearray(height * stride)
    prev = bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        ftype = raw[start]
        line = bytearray(raw[start + 1:start + 1 + stride])
        if ftype == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = prev[i]
                c = prev[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 0xFF
        elif ftype != 0:
            raise ValueError(f"{path}: bad filter type {ftype}")
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return width, height, channels, bytes(out)


def screen_rows(image, first_row, rows):
    width, _, channels, pixels = image
    stride = width * channels
    return pixels[first_row * stride:(first_row + rows) * stride], channels


def count_diff(a, b, channels):
    return sum(1 for i in range(0, min(len(a), len(b)), channels)
               if a[i:i + channels] != b[i:i + channels])


def distinct_colours(pixels, channels, limit=64):
    seen = set()
    for i in range(0, len(pixels), channels):
        seen.add(pixels[i:i + 3])
        if len(seen) >= limit:
            break
    return len(seen)


class Report:
    def __init__(self):
        self.failed = 0

    def check(self, ok, text):
        print(f"  {'PASS' if ok else 'FAIL'}  {text}")
        if not ok:
            self.failed += 1
        return ok

    def info(self, text):
        print(f"  ....  {text}")


def pc_region(pc):
    if MAIN_RAM[0] <= pc < MAIN_RAM[1]:
        return "main RAM"
    if 0x01000000 <= pc < 0x02000000:
        return "ITCM"
    if pc >= 0xFFFF0000:
        return "ARM9 BIOS"
    return None


def socket_is_live(path):
    probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        probe.settimeout(1)
        probe.connect(path)
        return True
    except OSError:
        return False
    finally:
        probe.close()


def launch(melonds, rom, socket_path, log_path, wait):
    if not os.path.isfile(rom):
        raise Unavailable(f"ROM not found: {rom} (build it with 'make' or 'make docker')")
    if socket_is_live(socket_path):
        raise Unavailable(f"an emulator is already serving {socket_path}, drop --launch")
    # A dead socket file left by a killed emulator is replaced by melonDS.
    env = dict(os.environ, SIM_IPC_SOCKET=socket_path)
    log = open(log_path, "wb")
    try:
        proc = subprocess.Popen([melonds, rom], stdout=log, stderr=subprocess.STDOUT, env=env)
    except OSError as exc:
        raise Unavailable(f"cannot start {melonds}: {exc}")
    deadline = time.time() + wait
    while time.time() < deadline:
        if socket_is_live(socket_path):
            return proc
        if proc.poll() is not None:
            raise Unavailable(f"melonDS exited at startup, see {log_path}")
        time.sleep(0.2)
    proc.terminate()
    raise Unavailable(f"melonDS did not create {socket_path} within {wait:.0f} s")


def wait_for_rom(ipc, wait):
    """After --launch the socket exists before the ROM has booted."""
    deadline = time.time() + wait
    while True:
        try:
            ipc.call("regs")
            return
        except Unavailable as exc:
            if "no emulation active" not in str(exc) or time.time() > deadline:
                raise
        time.sleep(0.3)


def run(args, ipc, report):
    os.makedirs(args.out, exist_ok=True)
    baseline_png = os.path.join(args.out, "baseline.png")
    moved_png = os.path.join(args.out, "moved.png")
    key_bit, yaw_step, pitch_step = BUTTON_EFFECT[args.button]

    print("[1] reset, pause, settle")
    ipc.call("ping")
    ipc.call("reset")
    ipc.call("pause")
    ipc.call("step", args.boot_frames)

    addr, how = find_telemetry(ipc, args.elf)
    if not report.check(addr is not None, "telemetry block found in main RAM"):
        return
    report.info(f"telemetry at 0x{addr:08X} (via {how})")

    # Boot time is not part of the contract: step on until the loop runs.
    t0 = read_telemetry(ipc, addr)
    extra = 0
    while t0["frame"] < 4 and extra < args.boot_limit:
        ipc.call("step", 10)
        extra += 10
        t0 = read_telemetry(ipc, addr)
    report.check(t0["frame"] >= 4, f"frame loop is running (tick {t0['frame']} after "
                                   f"{args.boot_frames + extra} emulated frames)")
    ipc.call("screenshot", baseline_png)

    print("[2] telemetry at baseline")
    report.check(t0["polys_submitted"] > 0 and t0["verts_submitted"] > 0,
                 f"geometry submitted: {t0['polys_submitted']} polys, {t0['verts_submitted']} verts")
    expected = baked_counts(args.assets)
    if expected:
        report.check((t0["polys_submitted"], t0["verts_submitted"]) == expected,
                     f"counts match the baked mesh pack {expected}")
    report.check(0 < t0["gx_polys"] <= 2048 and 0 < t0["gx_verts"] <= 6144,
                 f"hardware accepted {t0['gx_polys']} polys, {t0['gx_verts']} verts "
                 "(within the 2048 / 6144 budget)")
    report.check(t0["dl_words"] > 0, f"display lists sent by DMA: {t0['dl_words']} words")
    report.check(0 < t0["perm_used"] <= t0["perm_capacity"] and
                 0 < t0["staging_used"] <= t0["staging_capacity"] and
                 0 < t0["frame_peak"] <= t0["frame_capacity"],
                 f"arenas in range: perm {t0['perm_used']}/{t0['perm_capacity']}, "
                 f"staging {t0['staging_used']}/{t0['staging_capacity']}, "
                 f"frame {t0['frame_peak']}/{t0['frame_capacity']} bytes")
    report.check(t0["arena_overflows"] == 0, "no arena overflows")
    report.check(t0["polys_dropped"] == 0, "no dropped polygons")

    print(f"[3] hold '{args.button}' for {args.move_frames} frames")
    ipc.call("input", "--buttons", args.button)
    ipc.call("step", args.move_frames)
    t1 = read_telemetry(ipc, addr)
    ipc.call("screenshot", moved_png)
    regs = ipc.call("regs")
    ipc.call("input", "--clear")

    ticks = t1["frame"] - t0["frame"]
    want_ticks = args.move_frames // VBLANKS_PER_TICK
    report.check(abs(ticks - want_ticks) <= 1,
                 f"30 Hz timestep: {ticks} ticks in {args.move_frames} frames (expected {want_ticks})")
    report.check(t1["vblanks"] - t0["vblanks"] == args.move_frames,
                 f"VBlank counter advanced by {t1['vblanks'] - t0['vblanks']}")
    report.check(t1["keys"] & key_bit, f"input reached the game (keys=0x{t1['keys']:04X})")
    # The button may land one tick late, depending on where in the tick the
    # emulator was paused. Anything else is a determinism bug.
    yaw_delta = (t1["yaw"] - t0["yaw"]) & 0xFFFF
    pitch_delta = t1["pitch"] - t0["pitch"]
    ok_yaw = any(yaw_delta == (n * yaw_step) & 0xFFFF for n in (ticks, ticks - 1))
    ok_pitch = any(pitch_delta == max(PITCH_MIN, min(PITCH_MAX, t0["pitch"] + n * pitch_step))
                   - t0["pitch"] for n in (ticks, ticks - 1))
    report.check(ok_yaw and ok_pitch,
                 f"camera moved deterministically: yaw 0x{t0['yaw']:04X} -> 0x{t1['yaw']:04X}, "
                 f"pitch {t0['pitch']} -> {t1['pitch']}")
    report.check(t1["overruns"] == t0["overruns"], f"no missed ticks (overruns={t1['overruns']})")

    print("[4] screenshots")
    try:
        base, moved = decode_png(baseline_png), decode_png(moved_png)
    except (OSError, ValueError, zlib.error) as exc:
        report.check(False, f"screenshots readable ({exc})")
    else:
        report.check(base[:2] == moved[:2] and base[0] == SCREEN_W and base[1] >= SCREEN_H,
                     f"screenshot size {base[0]}x{base[1]}")
        top_a, ch = screen_rows(base, 0, SCREEN_H)
        top_b, _ = screen_rows(moved, 0, SCREEN_H)
        colours = distinct_colours(top_a, ch)
        report.check(colours >= 4, f"top screen shows a rendered scene ({colours}+ colours)")
        diff = count_diff(top_a, top_b, ch)
        report.check(diff >= args.min_diff,
                     f"top screen changed: {diff} of {SCREEN_W * SCREEN_H} pixels differ "
                     f"(minimum {args.min_diff})")
        if base[1] >= 2 * SCREEN_H:
            hud_a, _ = screen_rows(base, SCREEN_H, SCREEN_H)
            hud_b, _ = screen_rows(moved, SCREEN_H, SCREEN_H)
            report.check(distinct_colours(hud_a, ch) >= 2, "bottom screen shows the HUD text")
            report.check(count_diff(hud_a, hud_b, ch) > 0, "HUD counters changed")
    report.info(f"saved {baseline_png}")
    report.info(f"saved {moved_png}")

    print("[5] ARM9 registers")
    pc, sp, cpsr = regs["r15"], regs["r13"], regs["cpsr"]
    region = pc_region(pc)
    report.check(region is not None, f"PC 0x{pc:08X} is in {region or 'an unexpected region'}")
    report.check(0x02000000 <= sp < 0x04000000, f"SP 0x{sp:08X} is in RAM / DTCM")
    report.check((cpsr & 0x1F) in (0x10, 0x12, 0x13, 0x1F), f"CPSR mode 0x{cpsr & 0x1F:02X} is valid")

    if not args.skip_touch:
        print("[6] touch drag")
        dx = 48
        ipc.call("input", "--touch", f"100,96")
        ipc.call("step", 8)
        before = read_telemetry(ipc, addr)
        ipc.call("input", "--touch", f"{100 + dx},96")
        ipc.call("step", 8)
        ipc.call("input", "--clear")
        ipc.call("step", 4)
        after = read_telemetry(ipc, addr)
        delta = (after["yaw"] - before["yaw"]) & 0xFFFF
        want = (-dx * TOUCH_ANGLE_PER_PIXEL) & 0xFFFF
        report.check(delta == want, f"dragging {dx} px right turned the camera by "
                                    f"0x{delta:04X} (expected 0x{want:04X})")
        report.check(after["pitch"] == before["pitch"], "horizontal drag left the pitch alone")


def baked_counts(assets_dir):
    """Total (polys, verts) from the baked mesh pack, or None if absent."""
    try:
        with open(os.path.join(assets_dir, "bench.f3dm"), "rb") as f:
            data = f.read()
    except OSError:
        return None
    if data[:4] != b"F3DM" or struct.unpack_from("<H", data, 4) != (2,):
        return None
    count, = struct.unpack_from("<H", data, 6)
    polys = verts = 0
    for i in range(count):
        p, v = struct.unpack_from("<HH", data, 20 + 24 * i + 20)
        polys, verts = polys + p, verts + v
    return polys, verts


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Frietje3D smoke test through the melonDS agent IPC "
                    "(software renderer required for screenshots).")
    parser.add_argument("--socket", default=DEFAULT_SOCKET,
                        help="IPC socket (default: $SIM_IPC_SOCKET or /tmp/sim_ipc.sock)")
    parser.add_argument("--ipc-ctl", default=DEFAULT_IPC_CTL,
                        help="path to ipc_ctl.py (default: $F3D_IPC_CTL or %(default)s)")
    parser.add_argument("--elf", default=os.path.join(ROOT, "build", "frietje3d.elf"),
                        help="ARM9 ELF, used to locate the telemetry symbol")
    parser.add_argument("--assets", default=os.path.join(ROOT, "build", "assets"),
                        help="baked asset directory, used to cross-check the counts")
    parser.add_argument("--out", default=os.path.join(ROOT, "build", "verify"),
                        help="directory for baseline.png and moved.png")
    parser.add_argument("--boot-frames", type=int, default=60,
                        help="frames to run after reset before the baseline (default 60)")
    parser.add_argument("--boot-limit", type=int, default=600,
                        help="extra frames to wait for the frame loop (default 600)")
    parser.add_argument("--move-frames", type=int, default=30,
                        help="frames to hold the button (default 30)")
    parser.add_argument("--button", choices=sorted(BUTTON_EFFECT), default="right",
                        help="D-pad direction to hold (default right)")
    parser.add_argument("--min-diff", type=int, default=200,
                        help="minimum number of changed top-screen pixels (default 200)")
    parser.add_argument("--skip-touch", action="store_true", help="skip the touch-drag phase")
    parser.add_argument("--timeout", type=float, default=60, help="seconds per IPC call")
    parser.add_argument("--launch", metavar="MELONDS",
                        help="start this melonDS binary with the ROM, and stop it afterwards")
    parser.add_argument("--rom", default=os.path.join(ROOT, "frietje3d.nds"),
                        help="ROM for --launch (default: frietje3d.nds)")
    parser.add_argument("--keep-paused", action="store_true",
                        help="leave the emulator paused when done")
    args = parser.parse_args(argv)
    if args.boot_frames < 1 or args.move_frames < 2 * VBLANKS_PER_TICK:
        parser.error("--boot-frames must be >= 1 and --move-frames >= 4")

    report = Report()
    proc = None
    log_path = os.path.join(args.out, "melonds.log")
    try:
        ipc = Ipc(args.ipc_ctl, args.socket, args.timeout)
        if args.launch:
            os.makedirs(args.out, exist_ok=True)
            proc = launch(args.launch, args.rom, args.socket, log_path, wait=30)
            wait_for_rom(ipc, wait=30)
        try:
            run(args, ipc, report)
        finally:
            try:
                ipc.call("input", "--clear")
                if not args.keep_paused:
                    ipc.call("resume")
            except Unavailable:
                pass
    except Unavailable as exc:
        print(f"verify_ipc: {exc}", file=sys.stderr)
        return 2
    finally:
        if proc is not None:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
            # melonDS does not get to clean up when it is terminated.
            if os.path.exists(args.socket) and not socket_is_live(args.socket):
                os.unlink(args.socket)

    if proc is not None:
        try:
            with open(log_path, "r", errors="replace") as f:
                lines = [ln.strip() for ln in f if "F3D|" in ln]
            report.info(f"{len(lines)} structured log lines in {log_path}"
                        + (f", first: {lines[0]}" if lines else
                           " (melonDS only prints them at debug log level)"))
        except OSError:
            pass

    print(f"\nverify_ipc: {'FAILED, ' + str(report.failed) + ' check(s)' if report.failed else 'PASSED'}")
    return 1 if report.failed else 0


if __name__ == "__main__":
    sys.exit(main())
