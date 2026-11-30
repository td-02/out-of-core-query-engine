# Machine profile

Generated 2026-11-30 22:26 by `scripts/profile.py`. Raw records: `results/raw/profile-20261130-222618.jsonl`.

## Machine

| Item | Value |
|---|---|
| Chip | Apple M5 |
| macOS | 26.6.2 |
| Cores | 10: 4 performance ("Super") + 6 efficiency |
| Memory | 24 GiB |
| Page size | 16 KiB |
| Cache line | 128 B |
| P-core L1d / shared L2 | 128 KiB / 16 MiB |
| E-core L1d / shared L2 | 64 KiB / 6 MiB |

## Where each QoS class runs

One thread of pure integer work (one op = a step of four independent multiply/xor-shift chains). macOS can't pin threads on Apple silicon, so the QoS class is the only lever for steering work between core types. *Core type* comes from the kernel's P-core cycle counter; *CPUs* lists the CPU numbers the thread was seen on.

| QoS | Core type | CPUs | GHz | M ops/s | Cycles/op | nJ/op | Watts |
|---|---|---|---|---|---|---|---|
| `interactive` | P | 0,1,2,3,4,5,6,7,8,9 | 4.43 | 685 | 6.45 | 4.41 | 3.02 |
| `initiated` | P | 6,7,8,9 | 4.44 | 687 | 6.46 | 4.45 | 3.06 |
| `default` | P | 6,7,8,9 | 4.45 | 689 | 6.45 | 4.46 | 3.07 |
| `utility` | P | 6,7,8,9 | 4.45 | 688 | 6.46 | 4.45 | 3.06 |
| `background` | E | 0,1,2,3,4,5 | 1.07 | 197 | 5.35 | 0.36 | 0.07 |

`interactive` is 3.5x faster than `background` and costs 12.4x more energy per op.

## Multi-core scaling

Same work at `interactive` QoS with more threads. Past 4 threads the scheduler has to use E cores, so watch the speedup, the average clock and the P-core share of cycles.

| Threads | M ops/s | Speedup vs 1 | Avg GHz | P-core cycles | Watts | nJ/op |
|---|---|---|---|---|---|---|
| 1 | 683 | 1.00 | 4.41 | 100% | 3.0 | 4.42 |
| 2 | 1,350 | 1.98 | 4.36 | 100% | 6.0 | 4.46 |
| 4 | 2,617 | 3.83 | 4.22 | 99% | 11.5 | 4.38 |
| 6 | 3,754 | 5.50 | 3.83 | 73% | 12.6 | 3.35 |
| 8 | 4,824 | 7.06 | 3.60 | 58% | 13.5 | 2.80 |
| 10 | 5,676 | 8.31 | 3.48 | 49% | 14.2 | 2.50 |
| 6 (`background`) | 1,053 | 1.54 | 1.01 | 0% | 0.4 | 0.39 |

## Memory latency

Pointer chase through one random cycle with one node per 128-byte line, so every load misses the previous line and the prefetcher can't help. Look for the steps at each cache size above, then DRAM. With 16 KiB pages, TLB misses start later than they would with 4 KiB x86 pages.

| Working set | P-core ns | P-core cycles | E-core ns (`background`) | E-core cycles |
|---|---|---|---|---|
| 16 KiB | 0.74 | 3.0 | 2.83 | 3.0 |
| 32 KiB | 0.68 | 3.0 | 3.02 | 3.0 |
| 64 KiB | 0.68 | 3.0 | 3.08 | 3.0 |
| 128 KiB | 0.68 | 3.0 | 15.70 | 15.2 |
| 256 KiB | 2.65 | 11.8 | 16.65 | 16.9 |
| 512 KiB | 3.07 | 12.6 | 16.95 | 17.0 |
| 1 MiB | 3.42 | 15.2 | 15.68 | 15.3 |
| 2 MiB | 6.57 | 29.2 | 16.98 | 16.9 |
| 4 MiB | 6.90 | 30.7 | 19.06 | 18.7 |
| 8 MiB | 7.66 | 34.1 | 73.02 | 81.7 |
| 16 MiB | 18.29 | 81.5 | 219.30 | 240.3 |
| 32 MiB | 50.80 | 226.4 | 271.65 | 269.9 |
| 64 MiB | 82.86 | 369.2 | 278.25 | 276.2 |
| 128 MiB | 84.97 | 378.2 | 263.50 | 292.5 |
| 256 MiB | 86.19 | 383.6 | 240.61 | 270.8 |
| 512 MiB | 87.25 | 388.0 | – | – |
| 1 GiB | 89.18 | 396.7 | – | – |

## Memory bandwidth

Read-only streaming sum over 1G, split across threads.

| Threads | QoS | GB/s | GB/s per thread | Watts |
|---|---|---|---|---|
| 1 | `interactive` | 72.4 | 72.4 | 6.9 |
| 4 | `interactive` | 83.5 | 20.9 | 14.6 |
| 10 | `interactive` | 137.1 | 13.7 | 17.8 |
| 6 | `background` | 31.4 | 5.2 | 0.5 |

## SSD throughput and latency

`pread`/`pwrite` from a thread pool with `F_NOCACHE` on a 4 GiB file. Each thread keeps one I/O in flight, so *Threads* is the queue depth. *CPU cycles/KiB* is what the I/O path itself costs the CPU.

| Test | Block | Threads | GB/s | k IOPS | p50 µs | p99 µs | CPU cycles/KiB | Notes |
|---|---|---|---|---|---|---|---|---|
| read seq | 1M | 1 | 6.31 | 6 | 153 | 324 | 72 |  |
| read seq | 1M | 4 | 7.04 | 7 | 587 | 1,310 | 76 |  |
| read rand | 4K | 1 | 0.08 | 19 | 53 | 69 | 6,015 |  |
| read rand | 4K | 4 | 0.29 | 71 | 55 | 72 | 9,696 |  |
| read rand | 4K | 16 | 0.93 | 226 | 69 | 114 | 11,084 |  |
| read rand | 4K | 64 | 1.09 | 267 | 229 | 372 | 22,329 |  |
| read rand | 16K | 1 | 0.27 | 17 | 59 | 77 | 1,499 |  |
| read rand | 16K | 16 | 3.00 | 183 | 82 | 153 | 2,654 |  |
| read rand | 16K | 64 | 3.98 | 243 | 233 | 598 | 5,615 |  |
| write seq | 1M | 1 | 6.71 | 6 | 146 | 383 | 93 | final flush 67.1 ms |
| write rand | 16K | 4 | 2.63 | 161 | 24 | 37 | 3,357 | final flush 23.5 ms |

## Commit cost

One commit = write 4 KiB, then make it durable. `none` stops at the OS cache. On macOS, `fsync` hands the data to the drive but does not flush the drive's own cache. `barrier` (`F_BARRIERFSYNC`) adds a write-ordering barrier. `fullfsync` (`F_FULLFSYNC`) flushes the drive cache and is the only one meant to survive power loss. Threads commit independently, each to its own region of the file.

| Method | Threads | Commits/s | p50 µs | p99 µs | Max ms |
|---|---|---|---|---|---|
| `none` | 1 | 993,211 | 1 | 1 | 1.2 |
| `none` | 8 | 428,022 | 12 | 86 | 12.9 |
| `fsync` | 1 | 42,297 | 18 | 25 | 279.1 |
| `fsync` | 8 | 53,018 | 86 | 1,182 | 5.7 |
| `barrier` | 1 | 6,416 | 131 | 359 | 2.2 |
| `barrier` | 8 | 8,935 | 655 | 1,072 | 941.1 |
| `fullfsync` | 1 | 253 | 3,990 | 5,089 | 6.0 |
| `fullfsync` | 8 | 260 | 23,081 | 34,959 | 1,979.0 |

`fullfsync` throughput with 8 threads is 1.03x the single-thread rate. Near 1x means full flushes don't overlap, so batching many commits into one flush (group commit) is the only way to scale durable commits here.

## Sustained load (throttling)

4 threads of integer work at `interactive` QoS for 180 s with no pause, sampled every 3 s. First and last 18 s compared.

|  | Start | End | Change |
|---|---|---|---|
| Avg GHz | 4.23 | 4.09 | -3.3% |
| M ops/s | 2,628 | 2,542 | -3.3% |
| Watts | 12.7 | 11.7 | -8.4% |

Thermal state first left `nominal` after 144 s.

| t (s) | M ops/s | GHz | Watts | Thermal |
|---|---|---|---|---|
| 3 | 2,617 | 4.21 | 12.0 | nominal |
| 18 | 2,623 | 4.22 | 13.0 | nominal |
| 33 | 2,612 | 4.24 | 13.3 | nominal |
| 48 | 2,619 | 4.22 | 13.3 | nominal |
| 63 | 2,607 | 4.20 | 13.0 | nominal |
| 78 | 2,562 | 4.15 | 12.4 | nominal |
| 93 | 2,580 | 4.15 | 12.4 | nominal |
| 108 | 2,575 | 4.15 | 12.3 | nominal |
| 123 | 2,550 | 4.12 | 12.0 | nominal |
| 138 | 2,567 | 4.13 | 12.1 | nominal |
| 153 | 2,522 | 4.04 | 11.0 | fair |
| 168 | 2,468 | 3.98 | 10.4 | fair |

## Numbers for the project

- All 10 cores together deliver about 33.1 billion cycles/s (measured with 10 threads, before any throttling).
- Best SSD read throughput: 7.04 GB/s. That is about **4.7 CPU cycles per byte** the SSD can deliver: the budget for decompressing, hashing and partitioning spilled data before the CPU, not the SSD, becomes the bottleneck.
- If every core slows by the 3% seen under sustained load, that budget drops to about 4.5 cycles per byte. (Estimate: the throttling test only loads the P cores.)
- This profile run wrote about 9.0 GiB to the SSD.
- Profile took 4.8 minutes.
