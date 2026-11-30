#!/bin/bash
# Logs per-cluster CPU clock, power and thermal pressure once a second while
# you run a benchmark in another terminal. powermetrics needs root, so run:
#
#   sudo scripts/powermetrics.sh                     # writes results/powermetrics-<time>.txt
#   sudo scripts/powermetrics.sh my-run.txt
#
# Stop it with Ctrl-C. The benchmarks themselves don't need root: they read
# cycles, instructions and energy for their own process via proc_pid_rusage.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p results
out="${1:-results/powermetrics-$(date +%Y%m%d-%H%M%S).txt}"
echo "logging to $out (Ctrl-C to stop)"
exec powermetrics --samplers cpu_power,thermal -i 1000 -o "$out"
