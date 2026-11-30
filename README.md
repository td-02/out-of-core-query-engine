# Out-of-core query engine on a fanless M5

A vectorized query engine that keeps running TPC-H when the data is 10–20× larger
than RAM, by spilling to the SSD. It is built to answer one research question:

> Spilly (Kuschewski et al., SIGMOD 2025) picks no compression, LZ4 or ZSTD for each
> spilled run by weighing CPU cost against SSD speed. Does that choice stay
> near-optimal on a chip whose clock drifts with heat, where 6 of 10 cores are
> efficiency cores and threads can't be pinned? Does a controller that also reads
> thermal state and core type cut runtime or energy per query?

| Phase | Weeks | Build | Done when |
|---|---|---|---|
| **0. Measure the machine** | 1–2 | Benchmarks for cores, memory, SSD, commit cost and throttling; an A/B runner that copes with heat | `results/machine-profile.md` exists and runs repeat within a few percent |
| 1. In-memory engine | 3–8 | Columnar storage, vectorized scan/filter, hash join, hash aggregation, morsel-driven parallelism; hand-written plans for 5 TPC-H queries | Within ~1.5–2× of DuckDB at scale factor 10 |
| 2. Spilling | 9–16 | Hash operators that partition and spill under a memory budget, external sort, own async I/O layer | No performance cliff as the budget drops from 24 GB to 4 GB at SF 100+ |
| 3. Research | 17–24 | Reproduce Spilly's compression controller, then a heat- and core-aware version | Runtime and joules-per-query curves against DuckDB and Polars, plus a write-up |

## Layout

```
src/common/pm.h          timing, CPU/energy counters, QoS, args, JSON output
src/common/thermal.mm    macOS thermal state (Foundation)
src/bench/core_bench.cpp compute, throttle, memory bandwidth, memory latency
src/bench/ssd_bench.cpp  SSD read/write throughput and latency, commit cost
scripts/profile.py       runs the suite, writes results/machine-profile.md
scripts/run_ab.py        interleaved A/B comparisons with confidence intervals
scripts/throttle_report.py  turns a long throttle run into a timeline report
scripts/powermetrics.sh  per-cluster clock and power log (needs sudo)
data/                    benchmark files (git-ignored, safe to delete)
results/                 reports; raw JSON lines in results/raw and results/ab
```

## Build and run

```bash
make
```

```bash
python3 scripts/profile.py --quick
```

```bash
python3 scripts/profile.py
```

The quick run takes about a minute and checks that everything works. The full run takes
about 5 minutes, writes roughly 9 GB to the SSD, and loads the P cores for 3 minutes
at the end to measure throttling. `--skip-ssd` leaves the SSD alone.

Every benchmark prints one JSON object per line on stdout, so anything can be
scripted. Run either binary with no arguments for its options. Examples:

```bash
bin/core_bench compute --qos background --threads 6 --seconds 5
```

```bash
bin/core_bench throttle --threads 4 --seconds 300 --interval 5
```

```bash
bin/ssd_bench read --pattern rand --bs 16K --threads 32 --seconds 5
```

```bash
bin/ssd_bench sync --method fullfsync --threads 4 --seconds 3
```

## Comparing two things fairly

This laptop has no fan, so the second of two back-to-back runs can be slower just
because the chip is warmer. `run_ab.py` alternates the order (A B, B A, A B ...),
records the thermal state before every run, and reports a bootstrap confidence
interval for the per-round ratio:

```bash
python3 scripts/run_ab.py --name qos --metric mops_per_s --rounds 8 --wait-nominal --config "p=bin/core_bench compute --qos interactive" --config "e=bin/core_bench compute --qos background"
```

Pick one heat policy and stick to it for a whole experiment:
- `--wait-nominal` or `--cooldown S`: every run starts cool. Good for short benchmarks.
- `--soak S`: heat the chip first, so every run happens hot. Closer to a long query.

Report cycles and joules next to seconds. Cycles don't change when the clock drops,
and seconds do.

## What the numbers mean

- **Cycles, instructions, energy** come from `proc_pid_rusage(RUSAGE_INFO_V6)` for
  the benchmark's own process: all threads, with the P-core share split out. No root
  needed. The energy figure is the kernel's estimate, not a power meter. Use it to
  compare runs on this machine, not as absolute watts.
- **GHz** is cycles divided by CPU time, so it's the average clock while the threads
  were running. `p_ghz` and `e_ghz` split it by core type. Use those whenever
  threads run on both: the blended `ghz` moves when threads move between core types,
  even if neither clock changes.
- **QoS** is the only way to steer threads on Apple silicon; there's no pinning.
  On this machine only `background` lands on E cores. `utility` and up run on P
  cores when they're free. CPU numbers 0–5 are E cores and 6–9 are P cores.
- **Thermal state** (`nominal`/`fair`/`serious`/`critical`) is coarse. For
  per-cluster clocks, run `sudo scripts/powermetrics.sh` in another terminal.

## What 20 minutes of heat does

[results/throttle-allcore.md](results/throttle-allcore.md) has the full run: all
10 cores busy at `interactive` QoS for 20 minutes, on AC power.

- **Only the P cores slow down.** They go from 4.25 to 3.42 GHz (−19%), most of it
  in the first 8 minutes, and are nearly flat after minute 13. The E cores stay at
  2.96 GHz throughout.
- **The chip settles at about 8 W.** CPU power falls from 14.7 W to 8.1 W. Energy per
  op falls 41%: running hot is slower but much cheaper per op.
- **The gap between core types closes.** On this integer workload one P core starts
  1.18× as fast as an E core and ends at 0.95×. Total capacity of all 10 cores falls
  only 8.5%. (E cores need fewer cycles per op on this dependency-chain loop; wider or
  memory-heavy code favors P cores more, so measure the real operators.)
- **`thermalState` is too coarse to steer by.** It reads `fair` from 145 s to the end
  while the P clock keeps falling from 4.0 to 3.4 GHz. Measure the clock directly
  (cycles / CPU time from `proc_pid_rusage`), which is cheap enough to sample often.

For the research question: heat changes the *relative* speed of the two core types
more than the total. Total cycles per second fall about 10%, so the CPU budget per SSD
byte drops from about 4.9 to 4.5 cycles. But which core type should run compression or
partitioning can flip as the chip warms, and that is the heat-aware part worth testing
in Phase 3. Not measured yet: whether the SSD itself slows down when the chip is hot.

To repeat it (`caffeinate -i` keeps the Mac awake):

```bash
caffeinate -i bin/core_bench throttle --threads 10 --seconds 1200 --interval 5 > results/raw/throttle-allcore.jsonl
```

```bash
python3 scripts/throttle_report.py results/raw/throttle-allcore.jsonl --out results/throttle-allcore.md
```

## SSD wear

The SSD is soldered to the board, so writes are a budget, not free. Every SSD
record includes `bytes_written`, and the profile prints a total. Develop at small
sizes and save big runs for real experiments. To watch total writes:

```bash
brew install smartmontools
```

```bash
smartctl -a disk0 | grep -i "data units written"
```

For Phase 2, consider an external Thunderbolt NVMe drive for spill files.

## Known limits

- `F_NOCACHE` bypasses the file cache for aligned I/O, but it is not a guarantee
  like Linux `O_DIRECT`. If reads look impossibly fast, compare with `--cached`.
- `seq` with several threads means threads take consecutive blocks from a shared
  cursor, so each thread's own I/O is not strictly sequential.
- Writes to one file go through one vnode, so kernel locking may limit parallel
  writes more than the drive does.
- A short write test fits in the SSD's fast cache. Sustained writes over tens of GB
  will be slower, and measuring that costs wear.
- The throttling test in `profile.py` loads only the P cores, for 3 minutes. It shows
  the start of the slowdown, not where it settles; use the 20-minute all-core run for that.

## Phase 1 checklist

- [ ] Generate TPC-H data (`duckdb -c "INSTALL tpch; LOAD tpch; CALL dbgen(sf=10)"`, then export to Parquet)
- [ ] Choose a storage format: read Parquet, or convert to your own columnar files
- [ ] Vectors of ~1–2K values flowing through scan → filter → project
- [ ] Hash aggregation (Q1), then hash join (Q3), then multi-join (Q9, Q18)
- [ ] Morsel-driven work distribution, compared under `interactive` vs mixed QoS
- [ ] Benchmark each query against DuckDB with `run_ab.py`

## License

MIT. See [LICENSE](LICENSE).
