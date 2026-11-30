#!/usr/bin/env python3
"""Turn a `core_bench throttle` run into a markdown report.

    bin/core_bench throttle --threads 10 --seconds 1200 --interval 5 > results/raw/run.jsonl
    python3 scripts/throttle_report.py results/raw/run.jsonl --out results/throttle-allcore.md

Compares the start of the run with the end for each core type, finds when the
thermal state changed and when throughput fell by 5% and 10%, and prints a
per-minute timeline. Use --note to record conditions (power source, lid, surface).
"""
import argparse
import json
import os
import statistics
import sys


def load(path):
    recs = []
    with open(path) as fh:
        for line in fh:
            line = line.strip()
            if line.startswith("{"):
                recs.append(json.loads(line))
    ints = [r for r in recs if r.get("kind") == "interval"]
    summ = next((r for r in reversed(recs) if r.get("kind") == "summary"), None)
    if not ints:
        sys.exit(f"{path}: no interval records")
    return ints, summ


def mean(rs, key):
    vals = [r[key] for r in rs if r.get(key) is not None]
    return statistics.mean(vals) if vals else float("nan")


def fmt(x, nd=2):
    return "–" if x is None or x != x else f"{x:.{nd}f}"


def pct(a, b):
    return "–" if not a or a != a or b != b else f"{(b / a - 1) * 100:+.1f}%"


def table(header, rows):
    out = ["| " + " | ".join(header) + " |", "|" + "---|" * len(header)]
    out += ["| " + " | ".join(str(c) for c in row) + " |" for row in rows]
    return out + [""]


def first_drop(ints, base, frac, window):
    """First time the rolling mean of throughput falls below frac * base."""
    for i in range(window, len(ints) + 1):
        w = ints[i - window:i]
        if mean(w, "mops_per_s") < frac * base:
            return w[-1]["t_s"]
    return None


def per_core_speed(ints, start, end, iv):
    """Fit ops = a * P-core cycles + b * E-core cycles over all intervals.

    The P clock changing over the run is what separates the two terms, so the fit
    is skipped when it barely moves. a and b are ops per cycle on each core type.
    """
    rows = [(r["p_ghz"] * r["p_cpu_s"], r["e_ghz"] * r["e_cpu_s"], r["mops_per_s"] * r["wall_s"] / 1e3)
            for r in ints if r.get("p_ghz") and r.get("e_ghz")]
    pg = [r["p_ghz"] for r in ints if r.get("p_ghz")]
    if len(rows) < 10 or max(pg) - min(pg) < 0.2:
        return []
    s11 = sum(p * p for p, e, y in rows); s12 = sum(p * e for p, e, y in rows); s22 = sum(e * e for p, e, y in rows)
    t1 = sum(p * y for p, e, y in rows); t2 = sum(e * y for p, e, y in rows)
    det = s11 * s22 - s12 * s12
    if det <= 0:
        return []
    a, b = (t1 * s22 - t2 * s12) / det, (s11 * t2 - s12 * t1) / det  # ops per cycle
    if a <= 0 or b <= 0:
        return []
    out = ["## Speed of one core of each type", "",
           f"Fitted over all intervals: this workload takes {1 / a:.2f} cycles per op on a P core and "
           f"{1 / b:.2f} on an E core. Speed of one core = its clock / cycles per op. "
           "Capacity = all cores busy, which removes the effect of other processes taking CPU time.", ""]
    rws = []
    for label, rs in [("Start", start), ("End", end)]:
        p_ops, e_ops = mean(rs, "p_ghz") * a, mean(rs, "e_ghz") * b  # G ops/s per core
        rws.append([label, fmt(p_ops * 1e3, 0), fmt(e_ops * 1e3, 0), fmt(p_ops / e_ops),
                    fmt((4 * p_ops + 6 * e_ops) * 1e3, 0)])
    c0, c1 = float(rws[0][4]), float(rws[1][4])
    rws.append(["Change", pct(float(rws[0][1]), float(rws[1][1])), pct(float(rws[0][2]), float(rws[1][2])),
                pct(float(rws[0][3]), float(rws[1][3])), pct(c0, c1)])
    out += table(["", "P core (M ops/s)", "E core (M ops/s)", "P / E", "Capacity, 4P + 6E (M ops/s)"], rws)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("jsonl")
    ap.add_argument("--out", help="write markdown here (default: stdout)")
    ap.add_argument("--warmup-s", type=float, default=10,
                    help="ignore this much at the start while threads spread out (default 10)")
    ap.add_argument("--start-s", type=float, default=30, help="length of the 'start' window (default 30)")
    ap.add_argument("--end-s", type=float, default=120, help="length of the 'end' window (default 120)")
    ap.add_argument("--note", action="append", default=[], help="a line about test conditions (repeatable)")
    a = ap.parse_args()

    ints, summ = load(a.jsonl)
    iv = ints[1]["t_s"] - ints[0]["t_s"] if len(ints) > 1 else ints[0]["t_s"]
    dur = ints[-1]["t_s"]
    start = [r for r in ints if a.warmup_s + 1e-6 < r["t_s"] <= a.warmup_s + a.start_s + 1e-6]
    end = [r for r in ints if r["t_s"] > dur - a.end_s + 1e-6]
    base = mean(start, "mops_per_s")
    window = max(1, round(30 / iv))  # 30 s rolling window for drop detection

    md = ["# Sustained all-core load", ""]
    if summ:
        md += [f"`core_bench throttle --qos {summ['qos']} --threads {summ['threads']}` for {dur:.0f} s, "
               f"sampled every {iv:.0f} s. CPUs used: {summ['cpus_seen']}. "
               f"Source: `{os.path.relpath(a.jsonl)}`.", ""]
    md += [f"- {n}" for n in a.note] + ([""] if a.note else [])

    md += ["## Start vs end", "",
           f"Start is {a.warmup_s:.0f}–{a.warmup_s + a.start_s:.0f} s (the first {a.warmup_s:.0f} s are skipped "
           f"while threads spread out), end is the last {a.end_s:.0f} s. "
           "P and E clocks are cycles divided by CPU time on that core type, so they don't move "
           "when threads migrate between core types; the blended GHz does.", ""]
    rows = []
    for label, key, nd in [("Throughput (M ops/s)", "mops_per_s", 0), ("P-core GHz", "p_ghz", 2),
                           ("E-core GHz", "e_ghz", 2), ("Blended GHz", "ghz", 2),
                           ("P-core CPU s per interval", "p_cpu_s", 1), ("E-core CPU s per interval", "e_cpu_s", 1),
                           ("CPU watts (all)", "watts", 1), ("CPU watts (P cores)", "p_watts", 1)]:
        s0, s1 = mean(start, key), mean(end, key)
        rows.append([label, fmt(s0, nd), fmt(s1, nd), pct(s0, s1)])
    nj0 = mean(start, "watts") / base * 1e3 if base else float("nan")
    nj1 = mean(end, "watts") / mean(end, "mops_per_s") * 1e3
    rows.append(["Energy per op (nJ)", fmt(nj0, 2), fmt(nj1, 2), pct(nj0, nj1)])
    md += table(["", "Start", "End", "Change"], rows)

    md += per_core_speed(ints, start, end, iv)

    # Thermal transitions and throughput milestones.
    events = []
    prev = None
    for r in ints:
        if r["thermal"] != prev:
            events.append((r["t_s"], f"thermal state `{r['thermal']}`"))
            prev = r["thermal"]
    for frac in (0.95, 0.90, 0.80):
        t = first_drop(ints, base, frac, window)
        if t is not None:
            events.append((t, f"throughput below {frac * 100:.0f}% of start (30 s average)"))
    events.sort()
    md += ["## Events", ""]
    md += [f"- {t:.0f} s: {e}" for t, e in events] + [""]

    work = sum(r["mops_per_s"] * iv for r in ints)
    ideal = base * dur
    md += [f"Over the whole run the chip did {work / ideal * 100:.1f}% of the work it would have done "
           "at its starting speed.", ""]

    # Per-minute timeline.
    md += ["## Timeline (1-minute averages)", ""]
    rows = []
    per_min = max(1, round(60 / iv))
    for i in range(0, len(ints), per_min):
        chunk = ints[i:i + per_min]
        states = sorted({r["thermal"] for r in chunk},
                        key=["nominal", "fair", "serious", "critical"].index)
        rows.append([f"{chunk[-1]['t_s'] / 60:.0f}", fmt(mean(chunk, "mops_per_s"), 0),
                     fmt(mean(chunk, "p_ghz")), fmt(mean(chunk, "e_ghz")), fmt(mean(chunk, "watts"), 1),
                     fmt(mean(chunk, "p_watts"), 1), "/".join(states)])
    md += table(["Minute", "M ops/s", "P GHz", "E GHz", "Watts", "P watts", "Thermal"], rows)

    text = "\n".join(md)
    if a.out:
        with open(a.out, "w") as fh:
            fh.write(text)
        print(f"wrote {a.out}", file=sys.stderr)
    else:
        print(text)


if __name__ == "__main__":
    main()
