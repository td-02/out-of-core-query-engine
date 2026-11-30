# Sustained all-core load

`core_bench throttle --qos interactive --threads 10` for 1200 s, sampled every 5 s. CPUs used: 0,1,2,3,4,5,6,7,8,9. Source: `results/raw/throttle-allcore-20261201-002602.jsonl`.

- AC power (adapter attached, battery held at 80%), Low Power Mode off, thermal state nominal at start after a 60 s idle.

## Start vs end

Start is 10–40 s (the first 10 s are skipped while threads spread out), end is the last 120 s. P and E clocks are cycles divided by CPU time on that core type, so they don't move when threads migrate between core types; the blended GHz does.

|  | Start | End | Change |
|---|---|---|---|
| Throughput (M ops/s) | 5661 | 5331 | -5.8% |
| P-core GHz | 4.25 | 3.42 | -19.4% |
| E-core GHz | 2.96 | 2.96 | +0.0% |
| Blended GHz | 3.49 | 3.15 | -9.8% |
| P-core CPU s per interval | 19.5 | 19.9 | +2.1% |
| E-core CPU s per interval | 27.8 | 28.9 | +4.0% |
| CPU watts (all) | 14.7 | 8.1 | -44.7% |
| CPU watts (P cores) | 12.6 | 5.9 | -53.1% |
| Energy per op (nJ) | 2.60 | 1.53 | -41.3% |

## Speed of one core of each type

Fitted over all intervals: this workload takes 6.45 cycles per op on a P core and 5.31 on an E core. Speed of one core = its clock / cycles per op. Capacity = all cores busy, which removes the effect of other processes taking CPU time.

|  | P core (M ops/s) | E core (M ops/s) | P / E | Capacity, 4P + 6E (M ops/s) |
|---|---|---|---|---|
| Start | 659 | 558 | 1.18 | 5981 |
| End | 531 | 558 | 0.95 | 5470 |
| Change | -19.4% | +0.0% | -19.5% | -8.5% |

## Events

- 5 s: thermal state `nominal`
- 145 s: thermal state `fair`
- 205 s: throughput below 95% of start (30 s average)

Over the whole run the chip did 96.3% of the work it would have done at its starting speed.

## Timeline (1-minute averages)

| Minute | M ops/s | P GHz | E GHz | Watts | P watts | Thermal |
|---|---|---|---|---|---|---|
| 1 | 5681 | 4.23 | 2.96 | 14.8 | 12.6 | nominal |
| 2 | 5658 | 4.09 | 2.96 | 13.9 | 11.5 | nominal |
| 3 | 5557 | 4.00 | 2.96 | 12.7 | 10.2 | nominal/fair |
| 4 | 5523 | 3.94 | 2.96 | 12.2 | 9.7 | fair |
| 5 | 5434 | 3.78 | 2.96 | 10.6 | 8.2 | fair |
| 6 | 5557 | 3.72 | 2.96 | 10.0 | 7.7 | fair |
| 7 | 5545 | 3.68 | 2.96 | 9.7 | 7.4 | fair |
| 8 | 5495 | 3.63 | 2.96 | 9.4 | 7.0 | fair |
| 9 | 5502 | 3.60 | 2.96 | 9.2 | 6.9 | fair |
| 10 | 5463 | 3.57 | 2.96 | 9.0 | 6.7 | fair |
| 11 | 5449 | 3.54 | 2.96 | 8.8 | 6.5 | fair |
| 12 | 5401 | 3.51 | 2.96 | 8.6 | 6.4 | fair |
| 13 | 5307 | 3.46 | 2.96 | 8.3 | 6.1 | fair |
| 14 | 5368 | 3.47 | 2.96 | 8.4 | 6.2 | fair |
| 15 | 5383 | 3.47 | 2.96 | 8.4 | 6.1 | fair |
| 16 | 5390 | 3.46 | 2.96 | 8.4 | 6.1 | fair |
| 17 | 5359 | 3.43 | 2.96 | 8.2 | 5.9 | fair |
| 18 | 5354 | 3.42 | 2.96 | 8.2 | 5.9 | fair |
| 19 | 5324 | 3.42 | 2.96 | 8.1 | 5.9 | fair |
| 20 | 5338 | 3.42 | 2.96 | 8.2 | 5.9 | fair |
