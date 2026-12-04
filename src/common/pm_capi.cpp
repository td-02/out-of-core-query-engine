// C interface to the counters in pm.h, built as build/libpm.dylib so Python
// scripts (the DuckDB baseline) report exactly the same fields as the C++ tools.
//
//   pm_snapshot(out)                 fills 9 raw counters for this process
//   pm_counters_json(a, b, buf, n)   JSON object with the derived metrics for b - a

#include <cstring>

#include "pm.h"

namespace {
pm::Counters from(const uint64_t* x) {
  pm::Counters c;
  c.wall_ns = x[0];
  c.cpu_ns = x[1];
  c.p_cpu_ns = x[2];
  c.cycles = x[3];
  c.instructions = x[4];
  c.p_cycles = x[5];
  c.p_instructions = x[6];
  c.energy_nj = x[7];
  c.p_energy_nj = x[8];
  return c;
}
}  // namespace

extern "C" {

void pm_snapshot(uint64_t* out) {
  const pm::Counters c = pm::snapshot();
  const uint64_t v[9] = {c.wall_ns,  c.cpu_ns,         c.p_cpu_ns,  c.cycles,     c.instructions,
                         c.p_cycles, c.p_instructions, c.energy_nj, c.p_energy_nj};
  memcpy(out, v, sizeof v);
}

int pm_counters_json(const uint64_t* a, const uint64_t* b, char* buf, int len) {
  const std::string s = pm::Json().counters(from(b) - from(a)).str();
  if ((int)s.size() + 1 > len) return -1;
  memcpy(buf, s.c_str(), s.size() + 1);
  return (int)s.size();
}

int pm_thermal(void) { return pm_thermal_state(); }
}
