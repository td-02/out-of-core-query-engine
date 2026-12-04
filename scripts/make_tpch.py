#!/usr/bin/env python3
"""Generate TPC-H data with DuckDB and convert it to the engine's column files.

    .venv/bin/python scripts/make_tpch.py --sf 1
    .venv/bin/python scripts/make_tpch.py --sf 10

Writes two things under data/tpch/ (git-ignored):
  sf<N>.duckdb     DuckDB's own database, used as the baseline and to check answers
  sf<N>/<table>/   one file per column, read by bin/engine

Column file format (see src/engine/storage.h). Each table directory has a
_table.txt listing `rows <n>` and then one `<column> <type> [<scale>]` per line:
  i32, i64   little-endian integers
  dec <s>    int64 holding value * 10^s (TPC-H decimals are exact, so no floats)
  date       int32 days since 1970-01-01
  char       uint8, for one-character strings
  dict8      uint8 codes into <column>.dict (one value per line, sorted)
  str        bytes in <column>.bin, uint64 offsets in <column>.off (rows + 1 of them)
Comment columns are skipped unless --comments: none of the planned queries need
them and they are the bulkiest columns in the benchmark.
"""
import argparse
import os
import shutil
import sys
import time

import duckdb
import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TABLES = ["region", "nation", "supplier", "customer", "part", "partsupp", "orders", "lineitem"]


def log(msg):
    print(msg, file=sys.stderr, flush=True)


def sf_name(sf):
    return f"sf{sf:g}".replace(".", "_")


def generate(db_path, sf):
    if os.path.exists(db_path):
        log(f"{os.path.relpath(db_path, ROOT)} exists, skipping dbgen")
        return
    t = time.time()
    tmp = db_path + ".tmp"
    if os.path.exists(tmp):
        os.remove(tmp)
    con = duckdb.connect(tmp)
    con.execute("INSTALL tpch; LOAD tpch")
    con.execute(f"CALL dbgen(sf={sf})")
    con.execute("CHECKPOINT")
    con.close()
    os.rename(tmp, db_path)
    log(f"dbgen sf={sf:g}: {time.time() - t:.0f} s")


def plan_columns(con, table, comments):
    """Pick a storage type and a SELECT expression for every column."""
    cols = con.execute(
        "select column_name, data_type from information_schema.columns "
        f"where table_name = '{table}' order by ordinal_position").fetchall()
    plan = []
    for name, dtype in cols:
        if name.endswith("_comment") and not comments:
            continue
        if dtype == "INTEGER":
            plan.append((name, "i32", None, name))
        elif dtype == "BIGINT":
            plan.append((name, "i64", None, name))
        elif dtype.startswith("DECIMAL"):
            scale = int(dtype.rstrip(")").split(",")[1])
            plan.append((name, "dec", scale, f"cast({name} * {10 ** scale} as bigint)"))
        elif dtype == "DATE":
            plan.append((name, "date", None, f"cast({name} - DATE '1970-01-01' as integer)"))
        elif dtype == "VARCHAR":
            lo, hi, ndv = con.execute(
                f"select min(length({name})), max(length({name})), count(distinct {name}) from {table}").fetchone()
            if lo == hi == 1:
                plan.append((name, "char", None, f"cast(ascii({name}) as utinyint)"))
            elif ndv <= 256:
                values = [r[0] for r in con.execute(f"select distinct {name} from {table} order by 1").fetchall()]
                lit = "[" + ", ".join("'" + v.replace("'", "''") + "'" for v in values) + "]"
                plan.append((name, "dict8", values, f"cast(list_position({lit}, {name}) - 1 as utinyint)"))
            else:
                plan.append((name, "str", None, name))
        else:
            sys.exit(f"{table}.{name}: no mapping for type {dtype}")
    return plan


NUMPY = {"i32": np.int32, "i64": np.int64, "dec": np.int64, "date": np.int32, "char": np.uint8, "dict8": np.uint8}


def convert(con, out_dir, table, comments):
    t = time.time()
    plan = plan_columns(con, table, comments)
    tdir = os.path.join(out_dir, table)
    os.makedirs(tdir, exist_ok=True)
    # One query per table, so every column comes back in the same row order.
    exprs = ", ".join(f"{expr} as {name}" for name, _, _, expr in plan)
    data = con.execute(f"select {exprs} from {table}").fetchnumpy()
    rows = len(next(iter(data.values())))
    lines = [f"rows {rows}"]
    nbytes = 0
    for name, typ, extra, _ in plan:
        arr = data.pop(name)
        if isinstance(arr, np.ma.MaskedArray):
            if arr.mask.any():
                sys.exit(f"{table}.{name} has NULLs; the format has no NULL support")
            arr = arr.data
        base = os.path.join(tdir, name)
        if typ == "str":
            enc = [s.encode() for s in arr]
            off = np.zeros(rows + 1, dtype=np.uint64)
            np.cumsum([len(b) for b in enc], out=off[1:])
            with open(base + ".bin", "wb") as fh:
                fh.write(b"".join(enc))
            off.tofile(base + ".off")
            nbytes += int(off[-1]) + off.nbytes
        else:
            out = np.ascontiguousarray(arr, dtype=NUMPY[typ])
            if typ == "dict8" and (out == 255).any():  # list_position returned 0 -> not in dict
                sys.exit(f"{table}.{name}: value missing from dictionary")
            out.tofile(base + ".bin")
            nbytes += out.nbytes
            if typ == "dict8":
                with open(base + ".dict", "w") as fh:
                    fh.write("\n".join(extra) + "\n")
        lines.append(f"{name} {typ}" + (f" {extra}" if typ == "dec" else ""))
    with open(os.path.join(tdir, "_table.txt"), "w") as fh:
        fh.write("\n".join(lines) + "\n")
    log(f"  {table:<9} {rows:>11,} rows  {nbytes / 2**20:8.0f} MiB  {time.time() - t:5.1f} s")
    return nbytes


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sf", type=float, required=True, help="TPC-H scale factor (1 = 1 GB of raw data)")
    ap.add_argument("--out", default=os.path.join(ROOT, "data", "tpch"))
    ap.add_argument("--comments", action="store_true", help="also convert *_comment columns")
    ap.add_argument("--force", action="store_true", help="redo the column files even if they exist")
    a = ap.parse_args()

    os.makedirs(a.out, exist_ok=True)
    name = sf_name(a.sf)
    db_path = os.path.join(a.out, name + ".duckdb")
    col_dir = os.path.join(a.out, name)
    generate(db_path, a.sf)

    done = os.path.join(col_dir, "_done")
    if os.path.exists(done) and not a.force:
        log(f"{os.path.relpath(col_dir, ROOT)} already converted (use --force to redo)")
        return
    if os.path.exists(col_dir):
        shutil.rmtree(col_dir)
    t = time.time()
    con = duckdb.connect(db_path, read_only=True)
    log(f"converting to {os.path.relpath(col_dir, ROOT)}")
    total = sum(convert(con, col_dir, tbl, a.comments) for tbl in TABLES)
    con.close()
    open(done, "w").close()
    log(f"done: {total / 2**30:.2f} GiB in {time.time() - t:.0f} s")


if __name__ == "__main__":
    main()
