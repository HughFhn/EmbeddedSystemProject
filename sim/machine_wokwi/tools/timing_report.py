#!/usr/bin/env python3
"""Requirement 7 timing report from a timing-build run.

  python3 timing_report.py CAPTURE.vcd SERIAL.log --source simulated|measured [--out FILE]

CAPTURE.vcd channels: D0 servo PWM (GPIO 18), D1 green LED (13), D2 red LED (14),
D3 E-stop button (4), D4 SERVO_TICK (25), D5 SERVO_HOLD (26), D6 ESTOP_ISR (23).
Each requirement is reported from the firmware's statistics ("RT ..." log lines) and
from the pins. Exits 1 if any figure is outside its bound (see docs/timing.md).
"""
import argparse
import re
import statistics
import subprocess
import sys
from pathlib import Path

MS, S = 1000, 1_000_000
# (id, requirement, stat, lower, upper) in us
REQUIREMENTS = [
    ("T1", "Servo release period", "servo_period", 40 * MS, 60 * MS),
    ("T2", "NEAR -> servo hold", "near_to_hold", 0, 51 * MS),
    ("T3", "E-stop -> servo hold decision", "estop_to_hold", 0, 51 * MS),
    ("T4", "NEAR cleared -> servo moves", "grace", 4950 * MS, 5051 * MS),
    ("T5", "Last beacon -> tag expired", "expiry", 3000 * MS, 3111 * MS),
]
JITTER_BOUND = 10 * MS        # one tick
ESTOP_OUTPUT_BOUND = 71 * MS  # decision bound + one 20 ms PWM period
WINDOWS = ("base", "load")


def parse_log(text):
    # Strip colour codes and collapse CR/LF runs. Under heavy logging, lines can
    # run together, so no pattern relies on line ends.
    text = re.sub(r"[\r\n]+", "\n", re.sub(r"\x1b\[[0-9;]*m", "", text))
    stats = {}  # later reports overwrite earlier ones
    for m in re.finditer(r"RT win=(\w+) stat=(\w+) n=(\d+)(?: min=(-?\d+) mean=(-?\d+) max=(-?\d+))?", text):
        stats[(m[1], m[2])] = (int(m[3]),) + tuple(int(v) if v else None for v in m.group(4, 5, 6))
    runtime = re.findall(r"RT runtime stats.*?\n((?:[^\t\n]+\t\d+\t\t\S+\n)+)", text)
    windows = [(int(m[1]) * MS, "load" if m[2] == "ON" else "base")
               for m in re.finditer(r"\((\d+)\) rt_timing: load (ON|OFF)", text)]
    return stats, runtime[-1] if runtime else None, windows


def parse_vcd(path):
    text = Path(path).read_text()
    m = re.search(r"\$timescale\s+(\d+)\s*(\w+)", text)
    unit = {"s": 1e6, "ms": 1e3, "us": 1, "ns": 1e-3, "ps": 1e-6}[m[2]] * int(m[1])
    ids = dict(re.findall(r"\$var\s+\w+\s+\d+\s+(\S+)\s+(\S+)", text))
    edges = {name: [] for name in ids.values()}
    t = 0.0
    for tok in text.split("$enddefinitions", 1)[1].split():
        if tok[0] == "#":
            t = int(tok[1:]) * unit
        elif tok[0] in "01" and tok[1:] in ids and t > 0:  # t == 0: initial levels
            edges[ids[tok[1:]]].append((t, int(tok[0])))
    return edges


def times(ch, level):
    return [t for t, v in ch if v == level]


def first_after(ts, t0, limit):
    return next((t for t in ts if t0 < t <= t0 + limit), None)


def pin_measurements(e, window_of):
    pins = {}
    def add(t, stat, us):
        pins.setdefault((window_of(t), stat), []).append(us)
    tick = [t for t, _ in e["D4"]][1:]  # first edge can be rt_timing_init() driving the pin low
    for a, b in zip(tick, tick[1:]):
        add(b, "servo_period", b - a)
    for t in times(e["D2"], 1):
        h = first_after(times(e["D5"], 1), t, S)
        if h:
            add(t, "near_to_hold", h - t)
    for t in times(e["D2"], 0):
        h = first_after(times(e["D5"], 0), t, 6 * S)
        if h:
            add(t, "grace", h - t)
    estop = {}
    presses = times(e["D3"], 0)  # first edge of a bouncing press
    if presses:
        p = presses[0]
        estop["window"] = window_of(p)
        isr, hold = first_after(times(e["D6"], 1), p, S), first_after(times(e["D5"], 1), p, S)
        estop["isr"] = isr - p if isr else None
        estop["decision"] = hold - p if hold else None
        widths, rise = [], None
        for t, v in e["D0"]:
            if v:
                rise = t
            elif rise is not None:
                widths.append((rise, t - rise))
        changes = [t for (_, w0), (t, w1) in zip(widths, widths[1:]) if abs(w1 - w0) > 2 and t <= p + S]
        estop["last_move"] = changes[-1] - p if changes else None  # negative: before the press
    return pins, estop


def fmt(us):
    if us is None:
        return "-"
    return f"{us / MS:,.1f} ms" if abs(us) >= 100 * MS else f"{us / MS:.2f} ms" if abs(us) >= MS else f"{us:.0f} us"


def cell(n, lo, mean, hi):
    return f"{n} / {fmt(lo)} / {fmt(mean)} / {fmt(hi)}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("vcd")
    ap.add_argument("log")
    ap.add_argument("--source", choices=["simulated", "measured"], required=True)
    ap.add_argument("--out")
    args = ap.parse_args()

    stats, runtime, windows = parse_log(Path(args.log).read_text(errors="replace"))
    edges = parse_vcd(args.vcd)

    def window_of(t):  # capture and firmware clocks differ by well under a window
        return next((name for start, name in reversed(windows) if t >= start), "base")

    pins, estop = pin_measurements(edges, window_of)
    try:
        commit = subprocess.check_output(["git", "describe", "--always", "--dirty"], text=True).strip()
    except (OSError, subprocess.CalledProcessError):
        commit = "unknown"

    lines = [f"# Timing report: {args.source.upper()}", "",
             f"Firmware {commit}, timing build. Windows: base = load off, load = load on.", "",
             "| ID | Requirement | Window | Bound | Firmware n / min / mean / max | Pins n / min / mean / max | Result |",
             "|---|---|---|---|---|---|---|"]
    failures = 0

    def row(rid, title, win, bound, fw, pin, ok):
        nonlocal failures
        failures += ok is False
        result = "no data" if ok is None else "PASS" if ok else "FAIL"
        lines.append(f"| {rid} | {title} | {win} | {bound} | {fw} | {pin} | {result} |")

    for rid, title, stat, lo, hi in REQUIREMENTS:
        for win in WINDOWS:
            fw = stats.get((win, stat))
            fw = fw if fw and fw[1] is not None else None
            pv = pins.get((win, stat))
            vals = ([fw[1], fw[3]] if fw else []) + ([min(pv), max(pv)] if pv else [])
            ok = (min(vals) >= lo and max(vals) <= hi) if vals else None
            bound = f"{fmt(lo)} to {fmt(hi)}" if lo else f"<= {fmt(hi)}"
            row(rid, title, win, bound, cell(*fw) if fw else "-",
                cell(len(pv), min(pv), statistics.fmean(pv), max(pv)) if pv else "-", ok)
    for win in WINDOWS:
        fw = stats.get((win, "servo_period"))
        fw_spread = fw[3] - fw[1] if fw and fw[1] is not None else None
        pv = pins.get((win, "servo_period"))
        pin_spread = max(pv) - min(pv) if pv else None
        spreads = [s for s in (fw_spread, pin_spread) if s is not None]
        row("T1", "Release jitter (max - min period)", win, f"<= {fmt(JITTER_BOUND)}",
            fmt(fw_spread), fmt(pin_spread), max(spreads) <= JITTER_BOUND if spreads else None)
        missed = stats.get((win, "missed_releases"))
        if missed:
            row("T1", "Missed releases", win, "0", str(missed[0]), "-", missed[0] == 0)

    if estop:
        move = estop["last_move"]
        lines += ["", f"E-stop ({estop['window']} window, pins): button -> ISR {fmt(estop['isr'])}, "
                      f"-> hold decision {fmt(estop['decision'])}, last servo movement "
                      + (f"{fmt(-move)} before the press." if move is not None and move < 0 else f"{fmt(move)} after.")]
        if move is not None and move > ESTOP_OUTPUT_BOUND:
            failures += 1
            lines.append(f"FAIL: servo moved later than {fmt(ESTOP_OUTPUT_BOUND)} after the press.")

    lines += ["", "| Response time | Window | n / min / mean / max |", "|---|---|---|"]
    for stat in ("servo_response", "prox_response"):
        for win in WINDOWS:
            fw = stats.get((win, stat))
            if fw and fw[1] is not None:
                lines.append(f"| {stat} | {win} | {cell(*fw)} |")
    if runtime:
        lines += ["", "CPU time per task since boot (% of elapsed time per core):", "", "```", runtime.rstrip(), "```"]
    lines += ["", "All within bounds." if not failures else f"{failures} outside bounds."]

    report = "\n".join(lines) + "\n"
    print(report)
    if args.out:
        Path(args.out).write_text(report)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
