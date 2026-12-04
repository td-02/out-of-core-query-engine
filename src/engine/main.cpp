// bin/engine: run one TPC-H query on the column files and report timing.
//
//   bin/engine q1 --data data/tpch/sf10 --runs 5
//
// Loads the query's columns into memory (not timed), runs it --warmup times,
// then --runs timed times. Prints one JSON "run" record per timed run and a
// "summary" with the median time and CPU/energy counters over the timed runs.
// --result FILE writes the answer as CSV (see scripts/check_query.py).

#include <cstdio>
#include <fstream>

#include "queries.h"

using namespace eng;

static void usage() {
  fputs(
      "usage: engine <query> [--data data/tpch/sf1] [--threads N] [--qos inherit|interactive|...]\n"
      "                      [--morsel ROWS] [--warmup 1] [--runs 5] [--result FILE]\n"
      "queries:",
      stderr);
  for (const auto& q : all_queries()) fprintf(stderr, " %s", q.name.c_str());
  fputs("\n", stderr);
  exit(2);
}

static void write_csv(const Result& r, FILE* f) {
  auto cell = [](const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string q = "\"";
    for (char c : s) q += c == '"' ? std::string("\"\"") : std::string(1, c);
    return q + "\"";
  };
  for (size_t i = 0; i < r.header.size(); ++i) fprintf(f, "%s%s", i ? "," : "", cell(r.header[i]).c_str());
  fputc('\n', f);
  for (const auto& row : r.rows) {
    for (size_t i = 0; i < row.size(); ++i) fprintf(f, "%s%s", i ? "," : "", cell(row[i]).c_str());
    fputc('\n', f);
  }
}

int main(int argc, char** argv) {
  pm::Args a(argc, argv);
  if (a.mode().empty()) usage();
  const auto queries = all_queries();
  const QuerySpec* q = nullptr;
  for (const auto& x : queries)
    if (x.name == a.mode()) q = &x;
  if (!q) usage();

  ExecConfig cfg;
  cfg.threads = (int)a.num("threads", std::thread::hardware_concurrency());
  cfg.qos = a.str("qos", "inherit");
  if (cfg.qos != "inherit") pm::parse_qos(cfg.qos);  // validate early
  cfg.morsel_rows = a.bytes("morsel", 1 << 16);
  const int warmup = (int)a.num("warmup", 1);
  const int runs = (int)a.num("runs", 5);
  if (cfg.threads < 1 || runs < 1 || cfg.morsel_rows < 1) pm::die("--threads, --runs and --morsel must be >= 1");

  Database db(a.str("data", "data/tpch/sf1"));
  const uint64_t t_load = pm::now_ns();
  uint64_t loaded = 0;
  for (const auto& [table, cols] : q->inputs) loaded += db.load(table, cols);
  const double load_s = (pm::now_ns() - t_load) / 1e9;

  QueryStats st;
  Result res;
  for (int i = 0; i < warmup; ++i) res = q->run(db, cfg, st);

  std::vector<double> times;
  uint64_t morsels = 0, p_morsels = 0;
  const std::string th0 = pm::thermal_now();
  const pm::Counters c0 = pm::snapshot();
  for (int i = 0; i < runs; ++i) {
    st = QueryStats{};
    const uint64_t t0 = pm::now_ns();
    res = q->run(db, cfg, st);
    const double s = (pm::now_ns() - t0) / 1e9;
    times.push_back(s);
    for (const auto& w : st.workers) {
      morsels += w.morsels;
      p_morsels += w.p_morsels;
    }
    pm::Json().s("kind", "run").s("bench", "engine").s("query", q->name).u("run", i).n("query_s", s).print();
  }
  const pm::Counters d = pm::snapshot() - c0;

  std::vector<double> sorted = times;
  std::sort(sorted.begin(), sorted.end());
  const double median = sorted[sorted.size() / 2];
  pm::Json()
      .s("kind", "summary")
      .s("bench", "engine")
      .s("query", q->name)
      .s("data", db.dir())
      .u("threads", cfg.threads)
      .s("qos", cfg.qos)
      .u("morsel_rows", cfg.morsel_rows)
      .u("vector_size", kVectorSize)
      .u("runs", runs)
      .n("query_s", median)
      .n("best_s", sorted.front())
      .n("load_s", load_s)
      .u("bytes_loaded", loaded)
      .n("rows_per_s", st.rows_scanned / median)
      .n("p_morsel_share", morsels ? (double)p_morsels / morsels : NAN)
      .n("j_per_query", d.energy_nj / 1e9 / runs)
      .s("thermal_before", th0)
      .s("thermal_after", pm::thermal_now())
      .counters(d)
      .print();

  const std::string out = a.str("result", "");
  if (!out.empty()) {
    FILE* f = fopen(out.c_str(), "w");
    if (!f) pm::die("can't write " + out);
    write_csv(res, f);
    fclose(f);
  } else {
    write_csv(res, stderr);
  }
  fprintf(stderr, "%s: median %.1f ms over %d runs (best %.1f ms), %d threads, loaded %s in %.2f s\n",
          q->name.c_str(), median * 1e3, runs, sorted.front() * 1e3, cfg.threads, pm::human_bytes(loaded).c_str(),
          load_s);
  return 0;
}
