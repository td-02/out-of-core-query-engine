#!/usr/bin/env python3
"""Run a TPC-H query in DuckDB and report it the same way bin/engine does.

    .venv/bin/python scripts/duckdb_query.py 1 --data data/tpch/sf10 --runs 5

Opens data/tpch/sf<N>.duckdb (DuckDB's own storage, made by make_tpch.py), runs
the query --warmup times, then --runs timed times. Prints a JSON "run" record per
timed run and a "summary" with the median and the same CPU/energy counters as
the C++ tools (read through build/libpm.dylib). --result FILE writes the answer
as CSV.
"""
import argparse
import csv
import ctypes
import datetime
import decimal
import json
import os
import statistics
import sys
import time

import duckdb

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Counters:
    def __init__(self):
        path = os.path.join(ROOT, "build", "libpm.dylib")
        if not os.path.exists(path):
            sys.exit(f"{path} missing; run make")
        self.lib = ctypes.CDLL(path)
        self.Arr = ctypes.c_uint64 * 9

    def snap(self):
        a = self.Arr()
        self.lib.pm_snapshot(a)
        return a

    def diff(self, a, b):
        buf = ctypes.create_string_buffer(4096)
        if self.lib.pm_counters_json(a, b, buf, len(buf)) < 0:
            sys.exit("counter JSON too long")
        return json.loads(buf.value)

    def thermal(self):
        return ["nominal", "fair", "serious", "critical"][self.lib.pm_thermal()]


def db_path(data_dir):
    return data_dir.rstrip("/") + ".duckdb"


def query_text(con, nr):
    con.execute("LOAD tpch")
    return con.execute("select query from tpch_queries() where query_nr = ?", [nr]).fetchall()[0][0]


def cell(v):
    if isinstance(v, decimal.Decimal):
        return str(v)
    if isinstance(v, float):
        return repr(v)
    if isinstance(v, datetime.date):
        return v.isoformat()
    return str(v)


def write_csv(path, cols, rows):
    with open(path, "w", newline="") as fh:
        w = csv.writer(fh, lineterminator="\n")
        w.writerow(cols)
        for r in rows:
            w.writerow([cell(v) for v in r])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("query", type=int, help="TPC-H query number")
    ap.add_argument("--data", default="data/tpch/sf1", help="column-file dir; the .duckdb file next to it is used")
    ap.add_argument("--threads", type=int, default=os.cpu_count())
    ap.add_argument("--warmup", type=int, default=1)
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--result")
    a = ap.parse_args()

    path = db_path(a.data)
    if not os.path.exists(path):
        sys.exit(f"{path} missing; run scripts/make_tpch.py")
    pm = Counters()
    con = duckdb.connect(path, read_only=True)
    con.execute(f"SET threads = {a.threads}")
    sql = query_text(con, a.query)

    for _ in range(a.warmup):
        con.execute(sql).fetchall()
    times = []
    th0 = pm.thermal()
    c0 = pm.snap()
    for i in range(a.runs):
        t0 = time.perf_counter_ns()
        rows = con.execute(sql).fetchall()
        s = (time.perf_counter_ns() - t0) / 1e9
        times.append(s)
        print(json.dumps({"kind": "run", "bench": "duckdb", "query": f"q{a.query}", "run": i, "query_s": s}))
    c1 = pm.snap()
    cols = [d[0] for d in con.description]

    summary = {"kind": "summary", "bench": "duckdb", "query": f"q{a.query}", "data": a.data,
               "duckdb": duckdb.__version__, "threads": a.threads, "runs": a.runs,
               "query_s": sorted(times)[len(times) // 2], "best_s": min(times)}
    counters = pm.diff(c0, c1)
    summary["j_per_query"] = counters["energy_j"] / a.runs
    summary["thermal_before"] = th0
    summary["thermal_after"] = pm.thermal()
    summary.update(counters)
    print(json.dumps(summary), flush=True)

    if a.result:
        write_csv(a.result, cols, rows)
    print(f"duckdb q{a.query}: median {summary['query_s'] * 1e3:.1f} ms over {a.runs} runs "
          f"(best {summary['best_s'] * 1e3:.1f} ms), {a.threads} threads", file=sys.stderr)


if __name__ == "__main__":
    main()
