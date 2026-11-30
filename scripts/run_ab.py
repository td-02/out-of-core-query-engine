#!/usr/bin/env python3
"""Interleaved A/B runner for benchmarks on a fanless laptop that throttles.

Runs every config several times in alternating order (A B, then B A, then
A B ...), so slow drift in temperature hits each side equally. Reports the
median per config and a bootstrap 95% confidence interval for the per-round
ratio against the first config. Use at least 8 rounds before trusting a
small difference.

Example:
  python3 scripts/run_ab.py --name qos --metric mops_per_s --rounds 8 \\
      --config "interactive=bin/core_bench compute --qos interactive" \\
      --config "utility=bin/core_bench compute --qos utility"

Each command must print JSON lines on stdout; the last record with
"kind": "summary" is the one measured. Raw runs go to results/ab/.

Thermal policy (pick one, or none):
  --cooldown S     sleep S seconds before every run
  --wait-nominal   before every run, wait until macOS reports thermal state "nominal"
  --soak S         load every core for S seconds first, so all runs happen hot
"""
import argparse
import datetime
import json
import os
import random
import shlex
import statistics
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CORE_BENCH = os.path.join(ROOT, "bin", "core_bench")


def log(msg):
    print(msg, file=sys.stderr, flush=True)


def thermal():
    try:
        out = subprocess.run([CORE_BENCH, "thermal"], capture_output=True, text=True, timeout=10).stdout
        return json.loads(out.strip().splitlines()[-1])["thermal"]
    except Exception:
        return "unknown"


def wait_nominal(limit_s=600):
    start = time.time()
    state = thermal()
    if state == "nominal":
        return
    log(f"  waiting for thermal state to return to nominal (now {state})...")
    while time.time() - start < limit_s:
        time.sleep(5)
        if thermal() == "nominal":
            return
    log(f"  still not nominal after {limit_s:.0f} s; continuing anyway")


def run_once(cmd):
    p = subprocess.run(shlex.split(cmd), cwd=ROOT, capture_output=True, text=True)
    if p.returncode != 0:
        sys.stderr.write(p.stderr)
        sys.exit(f"command failed ({p.returncode}): {cmd}")
    summaries = [json.loads(line) for line in p.stdout.splitlines() if line.startswith("{")]
    summaries = [r for r in summaries if r.get("kind") == "summary"]
    if not summaries:
        sys.exit(f"no summary record from: {cmd}")
    return summaries[-1]


def bootstrap_ci(values, n=4000, alpha=0.05, seed=1):
    rng = random.Random(seed)
    k = len(values)
    meds = sorted(statistics.median(rng.choice(values) for _ in range(k)) for _ in range(n))
    return meds[int(alpha / 2 * n)], meds[int((1 - alpha / 2) * n) - 1]


def main():
    ap = argparse.ArgumentParser(
        description="Interleaved A/B benchmark runner.",
        epilog=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    ap.add_argument("--name", required=True, help="label for the results file")
    ap.add_argument("--metric", required=True, help="summary field to compare, e.g. mops_per_s, gbps, p99_us")
    ap.add_argument("--lower-is-better", action="store_true", help="for latencies, energy, cycles")
    ap.add_argument("--rounds", type=int, default=8)
    ap.add_argument("--config", action="append", required=True, metavar="LABEL=COMMAND")
    ap.add_argument("--cooldown", type=float, default=0)
    ap.add_argument("--wait-nominal", action="store_true")
    ap.add_argument("--soak", type=float, default=0)
    args = ap.parse_args()

    configs = []
    for c in args.config:
        label, sep, cmd = c.partition("=")
        if not sep or not label.strip() or not cmd.strip():
            ap.error(f"--config must look like LABEL=COMMAND, got {c!r}")
        configs.append((label.strip(), cmd.strip()))
    labels = [label for label, _ in configs]
    if len(configs) < 2:
        ap.error("give at least two --config entries")
    if len(set(labels)) != len(labels):
        ap.error("config labels must be unique")
    if not os.path.exists(CORE_BENCH):
        sys.exit("bin/core_bench not found; run `make` first")

    out_dir = os.path.join(ROOT, "results", "ab")
    os.makedirs(out_dir, exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    out_path = os.path.join(out_dir, f"{args.name}-{stamp}.jsonl")

    if args.soak > 0:
        log(f"heat-soaking all cores for {args.soak:.0f} s...")
        subprocess.run([CORE_BENCH, "compute", "--threads", str(os.cpu_count()), "--seconds", str(args.soak)],
                       capture_output=True)

    values = {label: [] for label in labels}
    states = []
    with open(out_path, "w") as out:
        for r in range(args.rounds):
            order = configs if r % 2 == 0 else configs[::-1]
            for pos, (label, cmd) in enumerate(order):
                if args.cooldown:
                    time.sleep(args.cooldown)
                if args.wait_nominal:
                    wait_nominal()
                state = thermal()
                rec = run_once(cmd)
                if rec.get(args.metric) is None:
                    sys.exit(f"metric {args.metric!r} missing from {label}'s summary; fields: {', '.join(sorted(rec))}")
                v = float(rec[args.metric])
                values[label].append(v)
                states.append(state)
                out.write(json.dumps({"round": r, "position": pos, "label": label, "cmd": cmd,
                                      "thermal_before": state, "metric": args.metric, "value": v,
                                      "record": rec}) + "\n")
                out.flush()
                log(f"round {r + 1}/{args.rounds}  {label:>14}: {v:.4g}  (thermal {state})")

    better = "lower" if args.lower_is_better else "higher"
    print(f"\n{args.metric} ({better} is better), {args.rounds} rounds, alternating order\n")
    print(f"{'config':>16} {'median':>12} {'min':>12} {'max':>12} {'spread':>8}")
    for label in labels:
        vs = values[label]
        med = statistics.median(vs)
        spread = (max(vs) - min(vs)) / med * 100 if med else float("nan")
        print(f"{label:>16} {med:>12.4g} {min(vs):>12.4g} {max(vs):>12.4g} {spread:>7.1f}%")

    base = labels[0]
    print()
    for label in labels[1:]:
        ratios = [b / a for a, b in zip(values[base], values[label]) if a]
        if len(ratios) < 2:
            print(f"{label} vs {base}: not enough rounds for a ratio")
            continue
        med = statistics.median(ratios)
        lo, hi = bootstrap_ci(ratios)
        line = f"{label} / {base} = {med:.3f}x  (95% CI {lo:.3f}-{hi:.3f})"
        if lo > 1 or hi < 1:
            wins = (med > 1) != args.lower_is_better
            pct = abs(med - 1) * 100
            line += f"  -> {label} is {pct:.1f}% {'better' if wins else 'worse'}"
        else:
            line += "  -> no clear difference with this many rounds"
        print(line)

    hot = sorted({s for s in states if s in ("serious", "critical")})
    if hot:
        print(f"\nwarning: some runs started in thermal state {', '.join(hot)}; consider --wait-nominal or --cooldown")
    print(f"\nraw runs: {os.path.relpath(out_path, ROOT)}")


if __name__ == "__main__":
    main()
