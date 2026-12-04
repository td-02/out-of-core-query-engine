#!/usr/bin/env python3
"""Check that bin/engine gives the same answer as DuckDB.

    .venv/bin/python scripts/check_query.py q1 --data data/tpch/sf1
    .venv/bin/python scripts/check_query.py all --data data/tpch/sf1

Runs the query once in each and compares cell by cell. Decimals must match
exactly, digit for digit at the same scale. Floating-point cells (averages) may
differ by a relative 1e-9, since the two engines divide in different orders.
"""
import argparse
import csv
import decimal
import math
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PY = sys.executable


def engine_queries():
    out = subprocess.run([os.path.join(ROOT, "bin", "engine")], capture_output=True, text=True).stderr
    line = next(l for l in out.splitlines() if l.startswith("queries:"))
    return line.split()[1:]


def read(path):
    with open(path, newline="") as fh:
        return list(csv.reader(fh))


def same(a, b):
    if a == b:
        return True
    try:
        da, db = decimal.Decimal(a), decimal.Decimal(b)
    except decimal.InvalidOperation:
        return False
    if "e" not in a.lower() + b.lower() and "." in a and "." in b and da.as_tuple().exponent == db.as_tuple().exponent:
        return da == db  # both exact decimals at the same scale
    fa, fb = float(a), float(b)
    return math.isclose(fa, fb, rel_tol=1e-9, abs_tol=1e-12)


def check(q, data, tmp):
    nr = int(q.lstrip("q"))
    ours, theirs = os.path.join(tmp, f"{q}-engine.csv"), os.path.join(tmp, f"{q}-duckdb.csv")
    subprocess.run([os.path.join(ROOT, "bin", "engine"), q, "--data", data, "--warmup", "0", "--runs", "1",
                    "--result", ours], check=True, capture_output=True)
    subprocess.run([PY, os.path.join(ROOT, "scripts", "duckdb_query.py"), str(nr), "--data", data,
                    "--warmup", "0", "--runs", "1", "--result", theirs], check=True, capture_output=True)
    a, b = read(ours), read(theirs)
    problems = []
    if a[0] != b[0]:
        problems.append(f"columns differ:\n  engine {a[0]}\n  duckdb {b[0]}")
    if len(a) != len(b):
        problems.append(f"row count: engine {len(a) - 1}, duckdb {len(b) - 1}")
    for i, (ra, rb) in enumerate(zip(a[1:], b[1:]), 1):
        for col, x, y in zip(a[0], ra, rb):
            if not same(x, y):
                problems.append(f"row {i} {col}: engine {x!r}, duckdb {y!r}")
    if problems:
        print(f"{q}: FAIL")
        for p in problems[:20]:
            print("  " + p)
        if len(problems) > 20:
            print(f"  ... {len(problems) - 20} more")
        return False
    print(f"{q}: ok ({len(a) - 1} rows, {len(a[0])} columns)")
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("query", help="q1, q3, ... or 'all'")
    ap.add_argument("--data", default="data/tpch/sf1")
    a = ap.parse_args()
    queries = engine_queries() if a.query == "all" else [a.query]
    with tempfile.TemporaryDirectory() as tmp:
        ok = all([check(q, a.data, tmp) for q in queries])
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
