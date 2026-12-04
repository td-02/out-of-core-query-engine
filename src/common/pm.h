#pragma once
// Shared helpers for the Phase 0 benchmarks: timing, process-wide CPU
// counters, thermal state, QoS steering, argument parsing and JSON output.
//
// Everything here works without root on macOS 26 on Apple silicon:
//  - proc_pid_rusage(RUSAGE_INFO_V6) reports cycles, instructions and an
//    energy estimate for this process, with the performance-core share split out.
//  - NSProcessInfo.thermalState gives a coarse thermal level (see thermal.mm).
//  - QoS classes are the only way to steer threads between P and E cores:
//    macOS on Apple silicon has no thread pinning.

#include <libproc.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

extern "C" int pm_thermal_state(void);  // thermal.mm

namespace pm {

[[noreturn]] inline void die(const std::string& msg) {
  fprintf(stderr, "error: %s\n", msg.c_str());
  exit(1);
}

// ---------------------------------------------------------------- time

inline uint64_t now_ns() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

inline void sleep_until_ns(uint64_t target) {
  const uint64_t now = now_ns();
  if (target > now) std::this_thread::sleep_for(std::chrono::nanoseconds(target - now));
}

inline uint64_t mach_ticks_to_ns(uint64_t ticks) {
  static const mach_timebase_info_data_t tb = [] {
    mach_timebase_info_data_t x{};
    mach_timebase_info(&x);
    return x;
  }();
  return (uint64_t)((__uint128_t)ticks * tb.numer / tb.denom);
}

// ---------------------------------------------------------------- thermal

inline const char* thermal_name(int s) {
  switch (s) {
    case 0: return "nominal";
    case 1: return "fair";
    case 2: return "serious";
    case 3: return "critical";
    default: return "unknown";
  }
}
inline std::string thermal_now() { return thermal_name(pm_thermal_state()); }

// ---------------------------------------------------------------- counters

// Process-wide totals: every thread, including ones that already exited.
struct Counters {
  uint64_t wall_ns = 0;
  uint64_t cpu_ns = 0;  // user + system CPU time
  uint64_t p_cpu_ns = 0;  // part of cpu_ns spent on performance cores
  uint64_t cycles = 0, instructions = 0;
  uint64_t p_cycles = 0, p_instructions = 0;  // part spent on performance cores
  uint64_t energy_nj = 0, p_energy_nj = 0;    // kernel's CPU energy estimate
};

inline Counters snapshot() {
  rusage_info_v6 ri{};
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, reinterpret_cast<rusage_info_t*>(&ri)) != 0)
    die("proc_pid_rusage(RUSAGE_INFO_V6) failed");
  Counters c;
  c.wall_ns = now_ns();
  c.cpu_ns = mach_ticks_to_ns(ri.ri_user_time + ri.ri_system_time);  // reported in mach ticks
  c.p_cpu_ns = mach_ticks_to_ns(ri.ri_user_ptime + ri.ri_system_ptime);
  c.cycles = ri.ri_cycles;
  c.instructions = ri.ri_instructions;
  c.p_cycles = ri.ri_pcycles;
  c.p_instructions = ri.ri_pinstructions;
  c.energy_nj = ri.ri_energy_nj;
  c.p_energy_nj = ri.ri_penergy_nj;
  return c;
}

inline Counters operator-(const Counters& b, const Counters& a) {
  Counters d;
  d.wall_ns = b.wall_ns - a.wall_ns;
  d.cpu_ns = b.cpu_ns - a.cpu_ns;
  d.p_cpu_ns = b.p_cpu_ns - a.p_cpu_ns;
  d.cycles = b.cycles - a.cycles;
  d.instructions = b.instructions - a.instructions;
  d.p_cycles = b.p_cycles - a.p_cycles;
  d.p_instructions = b.p_instructions - a.p_instructions;
  d.energy_nj = b.energy_nj - a.energy_nj;
  d.p_energy_nj = b.p_energy_nj - a.p_energy_nj;
  return d;
}

// ---------------------------------------------------------------- QoS and CPUs

struct QosName {
  const char* name;
  qos_class_t cls;
};
inline const QosName kQosClasses[] = {
    {"interactive", QOS_CLASS_USER_INTERACTIVE}, {"initiated", QOS_CLASS_USER_INITIATED},
    {"default", QOS_CLASS_DEFAULT},              {"utility", QOS_CLASS_UTILITY},
    {"background", QOS_CLASS_BACKGROUND},
};

inline qos_class_t parse_qos(const std::string& s) {
  for (const auto& q : kQosClasses)
    if (s == q.name) return q.cls;
  die("unknown --qos '" + s + "' (use interactive|initiated|default|utility|background)");
}

inline void set_qos(qos_class_t q) { pthread_set_qos_class_self_np(q, 0); }

inline unsigned current_cpu() {
  size_t c = 0;
  pthread_cpu_number_np(&c);
  return (unsigned)c;
}

inline std::string cpu_list(uint64_t mask) {
  std::string s;
  for (int i = 0; i < 64; ++i)
    if ((mask >> i) & 1) {
      if (!s.empty()) s += ',';
      s += std::to_string(i);
    }
  return s;
}

// Workers spin here until the main thread has taken its "before" snapshot.
struct StartGate {
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::atomic<bool> stop{false};

  void arrive_and_wait() {
    ready.fetch_add(1, std::memory_order_acq_rel);
    while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
  }
  void wait_for(int n) const {
    while (ready.load(std::memory_order_acquire) < n) std::this_thread::yield();
  }
};

// ---------------------------------------------------------------- misc

inline uint64_t splitmix64(uint64_t& x) {
  uint64_t z = (x += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

inline uint64_t round_up(uint64_t n, uint64_t align) { return (n + align - 1) / align * align; }

// "4096", "4K", "16k", "1M", "4G" -> bytes (binary units).
inline uint64_t parse_bytes(const std::string& s) {
  char* end = nullptr;
  const double v = strtod(s.c_str(), &end);
  if (end == s.c_str() || v < 0) die("bad size '" + s + "'");
  uint64_t mul = 1;
  switch (toupper((unsigned char)*end)) {
    case 0: break;
    case 'K': mul = 1ull << 10; break;
    case 'M': mul = 1ull << 20; break;
    case 'G': mul = 1ull << 30; break;
    case 'T': mul = 1ull << 40; break;
    default: die("bad size suffix in '" + s + "'");
  }
  return (uint64_t)(v * (double)mul);
}

inline std::string human_bytes(uint64_t n) {
  const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
  double v = (double)n;
  int u = 0;
  while (v >= 1024 && u < 4) {
    v /= 1024;
    ++u;
  }
  char buf[32];
  snprintf(buf, sizeof buf, v == (uint64_t)v ? "%.0f %s" : "%.1f %s", v, units[u]);
  return buf;
}

// ---------------------------------------------------------------- args

// Positional mode first, then --key value or --key=value. Names listed in
// `flags` are booleans and never take a value.
class Args {
 public:
  Args(int argc, char** argv, std::set<std::string> flags = {}) {
    for (int i = 1; i < argc; ++i) {
      std::string a = argv[i];
      if (a.rfind("--", 0) != 0) {
        pos_.push_back(a);
        continue;
      }
      std::string k = a.substr(2), v = "1";
      const auto eq = k.find('=');
      if (eq != std::string::npos) {
        v = k.substr(eq + 1);
        k = k.substr(0, eq);
      } else if (!flags.count(k)) {
        if (i + 1 >= argc) die("--" + k + " needs a value");
        v = argv[++i];
      }
      kv_[k] = v;
    }
  }
  std::string mode() const { return pos_.empty() ? "" : pos_[0]; }
  bool flag(const std::string& k) const { return kv_.count(k) && kv_.at(k) != "0"; }
  std::string str(const std::string& k, const std::string& def) const {
    auto it = kv_.find(k);
    return it == kv_.end() ? def : it->second;
  }
  double num(const std::string& k, double def) const {
    auto it = kv_.find(k);
    if (it == kv_.end()) return def;
    char* end = nullptr;
    const double v = strtod(it->second.c_str(), &end);
    if (*end) die("--" + k + " expects a number, got '" + it->second + "'");
    return v;
  }
  uint64_t bytes(const std::string& k, uint64_t def) const {
    auto it = kv_.find(k);
    return it == kv_.end() ? def : parse_bytes(it->second);
  }

 private:
  std::vector<std::string> pos_;
  std::map<std::string, std::string> kv_;
};

// ---------------------------------------------------------------- latency stats

struct LatencySummary {
  double mean_us = 0, p50_us = 0, p90_us = 0, p99_us = 0, p999_us = 0, max_us = 0;
};

inline LatencySummary summarize_latency_ns(std::vector<uint32_t>& v) {
  LatencySummary s;
  if (v.empty()) return s;
  std::sort(v.begin(), v.end());
  auto at = [&](double q) {
    const size_t i = std::min(v.size() - 1, (size_t)(q * (double)(v.size() - 1) + 0.5));
    return v[i] / 1e3;
  };
  long double sum = 0;
  for (uint32_t x : v) sum += x;
  s.mean_us = (double)(sum / v.size()) / 1e3;
  s.p50_us = at(0.50);
  s.p90_us = at(0.90);
  s.p99_us = at(0.99);
  s.p999_us = at(0.999);
  s.max_us = v.back() / 1e3;
  return s;
}

// ---------------------------------------------------------------- JSON lines

// One flat JSON object per line on stdout; scripts/ parse these.
class Json {
 public:
  Json& s(const char* k, const std::string& v) {
    key(k);
    out_ += '"';
    for (char c : v) {
      if (c == '"' || c == '\\') {
        out_ += '\\';
        out_ += c;
      } else if ((unsigned char)c < 0x20) {
        char buf[8];
        snprintf(buf, sizeof buf, "\\u%04x", c);
        out_ += buf;
      } else {
        out_ += c;
      }
    }
    out_ += '"';
    return *this;
  }
  Json& n(const char* k, double v) {
    key(k);
    if (!std::isfinite(v)) {
      out_ += "null";
    } else {
      char buf[40];
      snprintf(buf, sizeof buf, "%.6g", v);
      out_ += buf;
    }
    return *this;
  }
  Json& u(const char* k, uint64_t v) {
    key(k);
    out_ += std::to_string(v);
    return *this;
  }
  Json& b(const char* k, bool v) {
    key(k);
    out_ += v ? "true" : "false";
    return *this;
  }

  // Derived CPU metrics for a measured interval.
  Json& counters(const Counters& d) {
    n("wall_s", d.wall_ns / 1e9);
    n("cpu_s", d.cpu_ns / 1e9);
    u("cycles", d.cycles);
    u("instructions", d.instructions);
    n("ghz", d.cpu_ns ? (double)d.cycles / d.cpu_ns : NAN);  // average clock while running
    n("ipc", d.cycles ? (double)d.instructions / d.cycles : NAN);
    n("p_cycle_share", d.cycles ? (double)d.p_cycles / d.cycles : NAN);
    // Per-cluster clocks: with threads on both kinds of core, "ghz" moves when the
    // P/E mix moves, even if neither cluster changes speed.
    const uint64_t e_cpu_ns = d.cpu_ns > d.p_cpu_ns ? d.cpu_ns - d.p_cpu_ns : 0;
    n("p_cpu_s", d.p_cpu_ns / 1e9);
    n("e_cpu_s", e_cpu_ns / 1e9);
    n("p_ghz", d.p_cpu_ns > 1000000 ? (double)d.p_cycles / d.p_cpu_ns : NAN);
    n("e_ghz", e_cpu_ns > 1000000 ? (double)(d.cycles - d.p_cycles) / e_cpu_ns : NAN);
    n("energy_j", d.energy_nj / 1e9);
    n("p_energy_j", d.p_energy_nj / 1e9);
    n("watts", d.wall_ns ? (double)d.energy_nj / d.wall_ns : NAN);
    n("p_watts", d.wall_ns ? (double)d.p_energy_nj / d.wall_ns : NAN);
    return *this;
  }

  Json& latency(const LatencySummary& l) {
    n("lat_mean_us", l.mean_us);
    n("p50_us", l.p50_us);
    n("p90_us", l.p90_us);
    n("p99_us", l.p99_us);
    n("p999_us", l.p999_us);
    n("max_us", l.max_us);
    return *this;
  }

  std::string str() const { return out_ + "}"; }

  void print() const {
    fputs(out_.c_str(), stdout);
    fputs("}\n", stdout);
    fflush(stdout);
  }

 private:
  void key(const char* k) {
    out_ += first_ ? "" : ",";
    first_ = false;
    out_ += '"';
    out_ += k;
    out_ += "\":";
  }
  std::string out_ = "{";
  bool first_ = true;
};

}  // namespace pm
