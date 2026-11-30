#!/usr/bin/env python3
"""Phase 0 machine profile.

Runs the benchmark suite and writes a Markdown report covering:
  - which cores each QoS class lands on, and the clock and energy cost there
  - scaling across cores
  - memory latency and bandwidth
  - SSD throughput, latency and commit cost
  - how much the chip slows down under sustained load

  python3 scripts/profile.py              # full run, about 5 minutes
  python3 scripts/profile.py --quick      # smoke run, about 1 minute
  python3 scripts/profile.py --skip-ssd   # CPU and memory only, no SSD writes

The report goes to results/machine-profile.md (results/machine-profile-quick.md
with --quick). Every raw record goes to results/raw/profile-<timestamp>.jsonl.
"""
import argparse
import datetime
import json
import os
import statistics
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QOS_CLASSES = ["interactive", "initiated", "default", "utility", "background"]


def log(msg):
    print(msg, file=sys.stderr, flush=True)


def sysctl(key):
    p = subprocess.run(["sysctl", "-n", key], capture_output=True, text=True)
    return p.stdout.strip() if p.returncode == 0 else "?"


def fmt(x, nd=2):
    return "–" if x is None else f"{x:,.{nd}f}"


def human_bytes(n):
    n = float(n)
    for unit in ("B", "KiB", "MiB", "GiB", "TiB"):
        if n < 1024 or unit == "TiB":
            return f"{n:.0f} {unit}" if n == int(n) else f"{n:.1f} {unit}"
        n /= 1024


def core_kind(share):
    if share is None:
        return "?"
    if share > 0.9:
        return "P"
    if share < 0.1:
        return "E"
    return f"mixed ({share:.0%} P)"


def table(headers, rows):
    out = ["| " + " | ".join(headers) + " |", "|" + "|".join("---" for _ in headers) + "|"]
    out += ["| " + " | ".join(str(c) for c in row) + " |" for row in rows]
    return out + [""]


def ratio(a, b):
    return a / b if a is not None and b else None


class Suite:
    def __init__(self, raw_path):
        self.raw = open(raw_path, "w")

    def run(self, section, prog, *args):
        shown = " ".join([prog] + [str(a) for a in args])
        log(f"  $ {shown}")
        p = subprocess.run([os.path.join(ROOT, "bin", prog)] + [str(a) for a in args],
                           cwd=ROOT, capture_output=True, text=True)
        if p.returncode != 0:
            sys.stderr.write(p.stderr)
            sys.exit(f"benchmark failed: {shown}")
        recs = []
        for line in p.stdout.splitlines():
            if line.startswith("{"):
                r = json.loads(line)
                r["section"], r["cmd"] = section, shown
                self.raw.write(json.dumps(r) + "\n")
                recs.append(r)
        self.raw.flush()
        return recs

    def summary(self, section, prog, *args):
        recs = [r for r in self.run(section, prog, *args) if r.get("kind") == "summary"]
        if not recs:
            sys.exit(f"no summary from {prog} {args}")
        return recs[-1]


def thermal():
    out = subprocess.run([os.path.join(ROOT, "bin", "core_bench"), "thermal"], capture_output=True, text=True)
    try:
        return json.loads(out.stdout.strip().splitlines()[-1])["thermal"]
    except Exception:
        return "unknown"


def wait_nominal(limit_s):
    start = time.time()
    while thermal() != "nominal" and time.time() - start < limit_s:
        time.sleep(5)


def main():
    ap = argparse.ArgumentParser(description="Phase 0 machine profile.", epilog=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--quick", action="store_true", help="short runs, small sizes")
    ap.add_argument("--skip-ssd", action="store_true", help="CPU and memory only; writes nothing to the SSD")
    ap.add_argument("--ssd-file", default="data/ssd.dat")
    ap.add_argument("--out", help="report path (default results/machine-profile[-quick].md)")
    args = ap.parse_args()

    for prog in ("core_bench", "ssd_bench"):
        if not os.path.exists(os.path.join(ROOT, "bin", prog)):
            sys.exit("bin/ not built; run `make` first")

    q = args.quick
    T = 1.0 if q else 3.0  # seconds per CPU measurement
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    os.makedirs(os.path.join(ROOT, "results", "raw"), exist_ok=True)
    raw_path = os.path.join(ROOT, "results", "raw", f"profile-{stamp}.jsonl")
    out_path = args.out or os.path.join(ROOT, "results", "machine-profile-quick.md" if q else "machine-profile.md")
    S = Suite(raw_path)
    started = time.time()

    ncpu = int(sysctl("hw.ncpu"))
    n_p = int(sysctl("hw.perflevel0.logicalcpu"))
    n_e = int(sysctl("hw.perflevel1.logicalcpu"))
    macos = subprocess.run(["sw_vers", "-productVersion"], capture_output=True, text=True).stdout.strip()

    md = ["# Machine profile", "",
          f"Generated {datetime.datetime.now():%Y-%m-%d %H:%M} by `scripts/profile.py{' --quick' if q else ''}`. "
          f"Raw records: `{os.path.relpath(raw_path, ROOT)}`.", ""]
    if q:
        md += ["> Quick mode: short runs and small sizes. Good for checking the tools work, "
               "not for numbers to rely on.", ""]

    # ------------------------------------------------------------ machine
    md += ["## Machine", ""]
    md += table(["Item", "Value"], [
        ["Chip", sysctl("machdep.cpu.brand_string")],
        ["macOS", macos],
        ["Cores", f"{ncpu}: {n_p} performance (\"{sysctl('hw.perflevel0.name')}\") + {n_e} efficiency"],
        ["Memory", f"{int(sysctl('hw.memsize')) / 2**30:.0f} GiB"],
        ["Page size", human_bytes(int(sysctl("hw.pagesize")))],
        ["Cache line", f"{sysctl('hw.cachelinesize')} B"],
        ["P-core L1d / shared L2", f"{human_bytes(int(sysctl('hw.perflevel0.l1dcachesize')))} / "
                                   f"{human_bytes(int(sysctl('hw.perflevel0.l2cachesize')))}"],
        ["E-core L1d / shared L2", f"{human_bytes(int(sysctl('hw.perflevel1.l1dcachesize')))} / "
                                   f"{human_bytes(int(sysctl('hw.perflevel1.l2cachesize')))}"],
    ])

    # ------------------------------------------------------------ QoS
    log("QoS classes")
    qos = {c: S.summary("qos", "core_bench", "compute", "--qos", c, "--seconds", T) for c in QOS_CLASSES}
    md += ["## Where each QoS class runs", "",
           "One thread of pure integer work (one op = a step of four independent multiply/xor-shift chains). "
           "macOS can't pin threads on Apple silicon, so the QoS class is the only lever for steering work "
           "between core types. *Core type* comes from the kernel's P-core cycle counter; *CPUs* lists the "
           "CPU numbers the thread was seen on.", ""]
    md += table(["QoS", "Core type", "CPUs", "GHz", "M ops/s", "Cycles/op", "nJ/op", "Watts"], [
        [f"`{c}`", core_kind(r.get("p_cycle_share")), r.get("cpus_seen", ""), fmt(r.get("ghz")),
         fmt(r.get("mops_per_s"), 0), fmt(r.get("cycles_per_op")), fmt(r.get("nj_per_op")), fmt(r.get("watts"))]
        for c, r in qos.items()])
    i, b = qos["interactive"], qos["background"]
    sp, en = ratio(i["mops_per_s"], b["mops_per_s"]), ratio(i["nj_per_op"], b["nj_per_op"])
    if sp and en:
        md += [f"`interactive` is {sp:.1f}x faster than `background` and costs {en:.1f}x more energy per op.", ""]

    # ------------------------------------------------------------ scaling
    log("multi-core scaling")
    counts = sorted({1, 2, n_p, n_p + 2, ncpu - 2, ncpu} - {0})
    scal = [(t, S.summary("scaling", "core_bench", "compute", "--qos", "interactive", "--threads", t,
                          "--seconds", T)) for t in counts]
    e_only = S.summary("scaling", "core_bench", "compute", "--qos", "background", "--threads", n_e, "--seconds", T)
    base = scal[0][1]["mops_per_s"]
    rows = [[t, fmt(r["mops_per_s"], 0), fmt(r["mops_per_s"] / base), fmt(r["ghz"]),
             f"{r['p_cycle_share']:.0%}" if r.get("p_cycle_share") is not None else "–",
             fmt(r["watts"], 1), fmt(r["nj_per_op"])] for t, r in scal]
    rows.append([f"{n_e} (`background`)", fmt(e_only["mops_per_s"], 0), fmt(e_only["mops_per_s"] / base),
                 fmt(e_only["ghz"]), f"{e_only['p_cycle_share']:.0%}", fmt(e_only["watts"], 1),
                 fmt(e_only["nj_per_op"])])
    md += ["## Multi-core scaling", "",
           f"Same work at `interactive` QoS with more threads. Past {n_p} threads the scheduler has to use E cores, "
           "so watch the speedup, the average clock and the P-core share of cycles.", ""]
    md += table(["Threads", "M ops/s", "Speedup vs 1", "Avg GHz", "P-core cycles", "Watts", "nJ/op"], rows)
    all_cores = scal[-1][1]
    agg_cycles_per_s = all_cores["cycles"] / all_cores["wall_s"]

    # ------------------------------------------------------------ latency
    log("memory latency")
    per = 0.1 if q else 0.3
    p_lat = [r for r in S.run("latency", "core_bench", "latency", "--qos", "interactive",
                              "--max", "256M" if q else "1G", "--per-size", per) if r["kind"] == "point"]
    e_lat = {r["size_bytes"]: r for r in S.run("latency", "core_bench", "latency", "--qos", "background",
                                               "--max", "64M" if q else "256M", "--per-size", per)
             if r["kind"] == "point"}
    md += ["## Memory latency", "",
           "Pointer chase through one random cycle with one node per 128-byte line, so every load misses "
           "the previous line and the prefetcher can't help. Look for the steps at each cache size above, "
           "then DRAM. With 16 KiB pages, TLB misses start later than they would with 4 KiB x86 pages.", ""]
    md += table(["Working set", "P-core ns", "P-core cycles", "E-core ns (`background`)", "E-core cycles"], [
        [human_bytes(r["size_bytes"]), fmt(r["ns_per_load"]), fmt(r["cycles_per_load"], 1),
         fmt(e_lat.get(r["size_bytes"], {}).get("ns_per_load")),
         fmt(e_lat.get(r["size_bytes"], {}).get("cycles_per_load"), 1)] for r in p_lat])

    # ------------------------------------------------------------ bandwidth
    log("memory bandwidth")
    bw_size = "256M" if q else "1G"
    bw = [(t, "interactive", S.summary("membw", "core_bench", "membw", "--qos", "interactive", "--threads", t,
                                       "--size", bw_size, "--seconds", T)) for t in sorted({1, n_p, ncpu})]
    bw.append((n_e, "background", S.summary("membw", "core_bench", "membw", "--qos", "background",
                                            "--threads", n_e, "--size", bw_size, "--seconds", T)))
    md += ["## Memory bandwidth", "", f"Read-only streaming sum over {bw_size}, split across threads.", ""]
    md += table(["Threads", "QoS", "GB/s", "GB/s per thread", "Watts"], [
        [t, f"`{c}`", fmt(r["gbps"], 1), fmt(r["gbps_per_thread"], 1), fmt(r["watts"], 1)] for t, c, r in bw])

    # ------------------------------------------------------------ SSD
    best_read = None
    written = 0
    if not args.skip_ssd:
        log("SSD")
        f = args.ssd_file
        st = 1.0 if q else 3.0
        prep = S.summary("ssd", "ssd_bench", "prepare", "--file", f, "--size", "1G" if q else "4G")
        written += prep.get("bytes_written", 0)
        tests = [("read", "seq", "1M", 1), ("read", "seq", "1M", 4),
                 ("read", "rand", "4K", 1), ("read", "rand", "4K", 4), ("read", "rand", "4K", 16),
                 ("read", "rand", "4K", 64),
                 ("read", "rand", "16K", 1), ("read", "rand", "16K", 16), ("read", "rand", "16K", 64),
                 ("write", "seq", "1M", 1), ("write", "rand", "16K", 4)]
        rows = []
        for op, pat, bs, t in tests:
            extra = ["--max-bytes", "256M" if q else "2G"] if op == "write" else []
            r = S.summary("ssd", "ssd_bench", op, "--file", f, "--pattern", pat, "--bs", bs, "--threads", t,
                          "--seconds", st, *extra)
            written += r.get("bytes_written", 0)
            if op == "read":
                best_read = max(best_read or 0, r["gbps"])
            note = f"final flush {fmt(r.get('flush_ms'), 1)} ms" if op == "write" else ""
            rows.append([f"{op} {pat}", bs, t, fmt(r["gbps"]), fmt(r["kiops"], 0), fmt(r["p50_us"], 0),
                         fmt(r["p99_us"], 0), fmt(r["cycles_per_kib"], 0), note])
        md += ["## SSD throughput and latency", "",
               f"`pread`/`pwrite` from a thread pool with `F_NOCACHE` on a {human_bytes(prep['size_bytes'])} file. "
               "Each thread keeps one I/O in flight, so *Threads* is the queue depth. "
               "*CPU cycles/KiB* is what the I/O path itself costs the CPU.", ""]
        md += table(["Test", "Block", "Threads", "GB/s", "k IOPS", "p50 µs", "p99 µs", "CPU cycles/KiB", "Notes"],
                    rows)

        rows = []
        sync = {}
        for m in ("none", "fsync", "barrier", "fullfsync"):
            for t in (1, 8):
                r = S.summary("ssd", "ssd_bench", "sync", "--method", m, "--threads", t, "--seconds",
                              1 if q else 2)
                written += r.get("bytes_written", 0)
                sync[(m, t)] = r
                rows.append([f"`{m}`", t, fmt(r["commits_per_s"], 0), fmt(r["p50_us"], 0), fmt(r["p99_us"], 0),
                             fmt(r["max_us"] / 1e3, 1)])
        md += ["## Commit cost", "",
               "One commit = write 4 KiB, then make it durable. `none` stops at the OS cache. On macOS, `fsync` "
               "hands the data to the drive but does not flush the drive's own cache. `barrier` "
               "(`F_BARRIERFSYNC`) adds a write-ordering barrier. `fullfsync` (`F_FULLFSYNC`) flushes the drive "
               "cache and is the only one meant to survive power loss. Threads commit independently, each to "
               "its own region of the file.", ""]
        md += table(["Method", "Threads", "Commits/s", "p50 µs", "p99 µs", "Max ms"], rows)
        f1, f8 = sync[("fullfsync", 1)], sync[("fullfsync", 8)]
        md += [f"`fullfsync` throughput with 8 threads is {f8['commits_per_s'] / f1['commits_per_s']:.2f}x the "
               "single-thread rate. Near 1x means full flushes don't overlap, so batching many commits into one "
               "flush (group commit) is the only way to scale durable commits here.", ""]

    # ------------------------------------------------------------ throttling
    log("sustained load")
    wait_nominal(60 if q else 180)
    dur, iv = (20, 1) if q else (180, 3)
    recs = S.run("throttle", "core_bench", "throttle", "--qos", "interactive", "--threads", n_p,
                 "--seconds", dur, "--interval", iv)
    ints = [r for r in recs if r["kind"] == "interval"]
    k = max(1, len(ints) // 10)
    avg = lambda rs, key: statistics.mean(r[key] for r in rs if r.get(key) is not None)
    g0, g1 = avg(ints[:k], "ghz"), avg(ints[-k:], "ghz")
    m0, m1 = avg(ints[:k], "mops_per_s"), avg(ints[-k:], "mops_per_s")
    w0, w1 = avg(ints[:k], "watts"), avg(ints[-k:], "watts")
    first_hot = next((r["t_s"] for r in ints if r["thermal"] != "nominal"), None)
    md += ["## Sustained load (throttling)", "",
           f"{n_p} threads of integer work at `interactive` QoS for {dur} s with no pause, sampled every {iv} s. "
           f"First and last {k * iv} s compared.", ""]
    md += table(["", "Start", "End", "Change"], [
        ["Avg GHz", fmt(g0), fmt(g1), f"{(g1 / g0 - 1) * 100:+.1f}%"],
        ["M ops/s", fmt(m0, 0), fmt(m1, 0), f"{(m1 / m0 - 1) * 100:+.1f}%"],
        ["Watts", fmt(w0, 1), fmt(w1, 1), f"{(w1 / w0 - 1) * 100:+.1f}%"],
    ])
    md += [f"Thermal state first left `nominal` after {first_hot:.0f} s." if first_hot is not None
           else "Thermal state stayed `nominal` throughout.", ""]
    step = max(1, len(ints) // 12)
    md += table(["t (s)", "M ops/s", "GHz", "Watts", "Thermal"], [
        [fmt(r["t_s"], 0), fmt(r["mops_per_s"], 0), fmt(r["ghz"]), fmt(r["watts"], 1), r["thermal"]]
        for r in ints[::step]])

    # ------------------------------------------------------------ derived
    md += ["## Numbers for the project", ""]
    bullets = [f"All {ncpu} cores together deliver about {agg_cycles_per_s / 1e9:.1f} billion cycles/s "
               f"(measured with {ncpu} threads, before any throttling)."]
    if best_read:
        cpb = agg_cycles_per_s / (best_read * 1e9)
        bullets.append(f"Best SSD read throughput: {best_read:.2f} GB/s. That is about **{cpb:.1f} CPU cycles per "
                       "byte** the SSD can deliver: the budget for decompressing, hashing and partitioning "
                       "spilled data before the CPU, not the SSD, becomes the bottleneck.")
        if g1 < g0 * 0.98:
            bullets.append(f"If every core slows by the {(1 - g1 / g0) * 100:.0f}% seen under sustained load, that "
                           f"budget drops to about {cpb * g1 / g0:.1f} cycles per byte. "
                           "(Estimate: the throttling test only loads the P cores.)")
        else:
            bullets.append(f"The {dur} s sustained-load test didn't slow the clock, so this budget holds for "
                           "short bursts. Run the full profile, or a longer `core_bench throttle`, to see what "
                           "happens when the chip heats up.")
    if written:
        bullets.append(f"This profile run wrote about {human_bytes(written)} to the SSD.")
    bullets.append(f"Profile took {(time.time() - started) / 60:.1f} minutes.")
    md += [f"- {x}" for x in bullets] + [""]

    with open(out_path, "w") as fh:
        fh.write("\n".join(md))
    log(f"\nwrote {os.path.relpath(out_path, ROOT)}")


if __name__ == "__main__":
    main()
