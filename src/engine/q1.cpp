// TPC-H Q1: scan lineitem, filter on ship date, group by two flags, eight aggregates.
//
//   select l_returnflag, l_linestatus, sum(l_quantity), sum(l_extendedprice),
//          sum(l_extendedprice * (1 - l_discount)),
//          sum(l_extendedprice * (1 - l_discount) * (1 + l_tax)),
//          avg(l_quantity), avg(l_extendedprice), avg(l_discount), count(*)
//   from lineitem where l_shipdate <= date '1998-09-02'
//   group by l_returnflag, l_linestatus order by l_returnflag, l_linestatus
//
// Plan: each worker runs scan -> filter -> project -> hash aggregate into its own
// group table; the per-worker tables are merged at the end (only 4 groups).
//
// Fixed point: prices and rates have scale 2, so price * (100 - disc) has scale 4
// and that times (100 + tax) has scale 6. One row's charge fits in int64; the sums
// use __int128, as DuckDB does, so they can't overflow at large scale factors.

#include <algorithm>

#include "queries.h"

namespace eng {
namespace {

struct alignas(128) Aggs {
  GroupTable groups;
  lvec<int64_t> sum_qty, sum_price, sum_disc, count;
  lvec<__int128> sum_disc_price, sum_charge;

  void fit() {  // one accumulator per group
    const size_t g = groups.size();
    if (count.size() >= g) return;
    for (auto* v : {&sum_qty, &sum_price, &sum_disc, &count}) v->resize(g, 0);
    for (auto* v : {&sum_disc_price, &sum_charge}) v->resize(g, 0);
  }
};

Result run_q1(const Database& db, const ExecConfig& cfg, QueryStats& st) {
  const Table& li = db.table("lineitem");
  const auto* shipdate = li.col("l_shipdate").as<int32_t>();
  const auto* flag = li.col("l_returnflag").as<uint8_t>();
  const auto* status = li.col("l_linestatus").as<uint8_t>();
  const auto* qty = li.col("l_quantity").as<int64_t>();
  const auto* price = li.col("l_extendedprice").as<int64_t>();
  const auto* disc = li.col("l_discount").as<int64_t>();
  const auto* tax = li.col("l_tax").as<int64_t>();
  const int32_t cutoff = days_from_civil(1998, 9, 2);

  std::vector<Aggs> local(cfg.threads);
  st.workers = run_morsels(cfg, li.rows, [&](int w, uint64_t begin, uint64_t end) {
    Aggs& a = local[w];
    sel_t sel[kVectorSize];
    uint64_t key[kVectorSize];
    uint32_t gid[kVectorSize];
    int64_t disc_price[kVectorSize], charge[kVectorSize];

    for (uint64_t r = begin; r < end; r += kVectorSize) {
      const uint32_t n = (uint32_t)std::min<uint64_t>(kVectorSize, end - r);
      const uint32_t m = select_le(shipdate + r, n, cutoff, sel);
      const Sel s{sel};

      pack_u8_pair(flag + r, status + r, s, m, key);
      a.groups.find_or_insert(key, m, gid);
      a.fit();

      mul_one_minus(price + r, s, disc + r, s, 100, m, disc_price);
      mul_one_plus(disc_price, Flat{}, tax + r, s, 100, m, charge);

      agg_sum(qty + r, s, gid, m, a.sum_qty.data());
      agg_sum(price + r, s, gid, m, a.sum_price.data());
      agg_sum(disc + r, s, gid, m, a.sum_disc.data());
      agg_sum(disc_price, Flat{}, gid, m, a.sum_disc_price.data());
      agg_sum(charge, Flat{}, gid, m, a.sum_charge.data());
      agg_count(gid, m, a.count.data());
    }
  });
  st.rows_scanned = li.rows;

  // Merge per-worker partial aggregates.
  Aggs total;
  for (const Aggs& a : local) {
    for (uint32_t g = 0; g < a.groups.size(); ++g) {
      const uint64_t k = a.groups.key(g);
      uint32_t t;
      total.groups.find_or_insert(&k, 1, &t);
      total.fit();
      total.sum_qty[t] += a.sum_qty[g];
      total.sum_price[t] += a.sum_price[g];
      total.sum_disc[t] += a.sum_disc[g];
      total.sum_disc_price[t] += a.sum_disc_price[g];
      total.sum_charge[t] += a.sum_charge[g];
      total.count[t] += a.count[g];
    }
  }

  std::vector<uint32_t> order(total.groups.size());
  for (uint32_t g = 0; g < order.size(); ++g) order[g] = g;
  std::sort(order.begin(), order.end(),
            [&](uint32_t x, uint32_t y) { return total.groups.key(x) < total.groups.key(y); });

  Result res;
  res.header = {"l_returnflag", "l_linestatus", "sum_qty",   "sum_base_price", "sum_disc_price",
                "sum_charge",   "avg_qty",      "avg_price", "avg_disc",       "count_order"};
  for (uint32_t g : order) {
    const uint64_t k = total.groups.key(g);
    const double n = (double)total.count[g];
    res.rows.push_back({std::string(1, (char)(k >> 8)), std::string(1, (char)(k & 0xff)),
                        format_dec(total.sum_qty[g], 2), format_dec(total.sum_price[g], 2),
                        format_dec(total.sum_disc_price[g], 4), format_dec(total.sum_charge[g], 6),
                        format_double(total.sum_qty[g] / 100.0 / n), format_double(total.sum_price[g] / 100.0 / n),
                        format_double(total.sum_disc[g] / 100.0 / n), std::to_string(total.count[g])});
  }
  return res;
}

}  // namespace

QuerySpec q1_spec() {
  return {"q1",
          {{"lineitem",
            {"l_shipdate", "l_returnflag", "l_linestatus", "l_quantity", "l_extendedprice", "l_discount", "l_tax"}}},
          run_q1};
}

}  // namespace eng
