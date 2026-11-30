// core_bench: CPU and memory micro-benchmarks, steered to P or E cores by QoS class.
//
//   core_bench compute  [--qos interactive] [--threads 1] [--seconds 3]
//   core_bench throttle [--qos interactive] [--threads 4] [--seconds 120] [--interval 2]
//   core_bench membw    [--qos interactive] [--threads 1] [--seconds 3] [--size 1G]
//   core_bench latency  [--qos interactive] [--min 16K] [--max 1G] [--per-size 0.3]
//   core_bench thermal
//
// Prints one JSON object per line on stdout. Records have "kind": "interval"
// (throttle timeline), "point" (one latency size) or "summary" (the result).
// Human-readable notes go to stderr.

#include <numeric>

#include "../common/pm.h"

using namespace pm;

namespace {

constexpr const char* kUsage =
    "usage:\n"
    "  core_bench compute  [--qos interactive] [--threads 1] [--seconds 3]\n"
    "  core_bench throttle [--qos interactive] [--threads 4] [--seconds 120] [--interval 2]\n"
    "  core_bench membw    [--qos interactive] [--threads 1] [--seconds 3] [--size 1G]\n"
    "  core_bench latency  [--qos interactive] [--min 16K] [--max 1G] [--per-size 0.3]\n"
    "  core_bench thermal\n"
    "QoS classes: interactive initiated default utility background\n";

struct alignas(128) Slot {         // one per thread, padded to a cache line
  std::atomic<uint64_t> work{0};   // ops (compute) or bytes (membw), published while running
  uint64_t cpus = 0;               // bitmask of CPU numbers this thread was seen on
  uint64_t sink = 0;               // keeps results live so the loop can't be optimized away
};

uint64_t total_work(const std::vector<Slot>& slots) {
  uint64_t t = 0;
  for (const auto& s : slots) t += s.work.load(std::memory_order_relaxed);
  return t;
}

uint64_t all_cpus(const std::vector<Slot>& slots) {
  uint64_t m = 0;
  for (const auto& s : slots) m |= s.cpus;
  return m;
}

int parse_threads(const Args& a, int def) {
  const int t = (int)a.num("threads", def);
  if (t < 1 || t > 64) die("--threads must be between 1 and 64");
  return t;
}

// ---------------------------------------------------------------- compute

// One op = one step of four independent 64-bit multiply/xor-shift chains.
// Pure integer work with no memory traffic, so it tracks clock speed and ILP.
void compute_worker(Slot* slot, qos_class_t qos, StartGate* gate) {
  set_qos(qos);
  uint64_t a = 1, b = 2, c = 3, d = 4, ops = 0, cpus = 0;
  constexpr uint64_t kBlock = 1 << 16;
  gate->arrive_and_wait();
  while (!gate->stop.load(std::memory_order_relaxed)) {
    for (uint64_t i = 0; i < kBlock; ++i) {
      a = a * 0x9E3779B97F4A7C15ull + 1;
      a ^= a >> 29;
      b = b * 0xBF58476D1CE4E5B9ull + 3;
      b ^= b >> 31;
      c = c * 0x94D049BB133111EBull + 5;
      c ^= c >> 27;
      d = d * 0xD6E8FEB86659FD93ull + 7;
      d ^= d >> 33;
    }
    ops += kBlock;
    cpus |= 1ull << current_cpu();
    slot->work.store(ops, std::memory_order_relaxed);
  }
  slot->cpus = cpus;
  slot->sink = a ^ b ^ c ^ d;
}

int run_compute(const Args& a, bool throttle) {
  const std::string qos_name = a.str("qos", "interactive");
  const qos_class_t qos = parse_qos(qos_name);
  const int threads = parse_threads(a, throttle ? 4 : 1);
  const double seconds = a.num("seconds", throttle ? 120 : 3);
  const double interval = a.num("interval", throttle ? 2 : 0);
  const char* test = throttle ? "throttle" : "compute";

  std::vector<Slot> slots(threads);
  StartGate gate;
  std::vector<std::thread> pool;
  for (int t = 0; t < threads; ++t) pool.emplace_back(compute_worker, &slots[t], qos, &gate);
  gate.wait_for(threads);

  const std::string th0 = thermal_now();
  const Counters c0 = snapshot();
  gate.go.store(true, std::memory_order_release);

  Counters prev = c0;
  uint64_t prev_work = 0;
  const double step = interval > 0 ? interval : seconds;
  for (int k = 1;; ++k) {
    const double t = std::min(seconds, k * step);
    sleep_until_ns(c0.wall_ns + (uint64_t)(t * 1e9));
    if (interval > 0) {
      const Counters cur = snapshot();
      const uint64_t w = total_work(slots);
      const Counters d = cur - prev;
      Json()
          .s("kind", "interval")
          .s("bench", "core")
          .s("test", test)
          .n("t_s", (cur.wall_ns - c0.wall_ns) / 1e9)
          .n("mops_per_s", (double)(w - prev_work) * 1e3 / d.wall_ns)
          .s("thermal", thermal_now())
          .counters(d)
          .print();
      prev = cur;
      prev_work = w;
    }
    if (t >= seconds) break;
  }

  gate.stop.store(true, std::memory_order_relaxed);
  for (auto& th : pool) th.join();
  const Counters d = snapshot() - c0;
  const uint64_t ops = total_work(slots);
  uint64_t sink = 0;
  for (const auto& s : slots) sink ^= s.sink;

  Json()
      .s("kind", "summary")
      .s("bench", "core")
      .s("test", test)
      .s("qos", qos_name)
      .u("threads", threads)
      .u("ops", ops)
      .n("mops_per_s", (double)ops * 1e3 / d.wall_ns)
      .n("ns_per_op_per_thread", (double)threads * d.wall_ns / ops)
      .n("cycles_per_op", (double)d.cycles / ops)
      .n("nj_per_op", (double)d.energy_nj / ops)
      .s("cpus_seen", cpu_list(all_cpus(slots)))
      .s("thermal_before", th0)
      .s("thermal_after", thermal_now())
      .u("sink", sink & 0xff)
      .counters(d)
      .print();
  fprintf(stderr, "%s qos=%s threads=%d: %.0f M ops/s, %.2f GHz, %.1f W, cpus %s\n", test,
          qos_name.c_str(), threads, (double)ops * 1e3 / d.wall_ns,
          (double)d.cycles / d.cpu_ns, (double)d.energy_nj / d.wall_ns,
          cpu_list(all_cpus(slots)).c_str());
  return 0;
}

// ---------------------------------------------------------------- memory bandwidth

void membw_worker(Slot* slot, qos_class_t qos, StartGate* gate, const uint64_t* p, size_t words) {
  set_qos(qos);
  uint64_t bytes = 0, cpus = 0, acc = 0;
  gate->arrive_and_wait();
  while (!gate->stop.load(std::memory_order_relaxed)) {
    asm volatile("" ::: "memory");  // force a real re-read on every pass
    uint64_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for (size_t i = 0; i < words; i += 4) {
      s0 += p[i];
      s1 += p[i + 1];
      s2 += p[i + 2];
      s3 += p[i + 3];
    }
    acc += s0 + s1 + s2 + s3;
    bytes += words * 8;
    cpus |= 1ull << current_cpu();
    slot->work.store(bytes, std::memory_order_relaxed);
  }
  slot->cpus = cpus;
  slot->sink = acc;
}

int run_membw(const Args& a) {
  const std::string qos_name = a.str("qos", "interactive");
  const qos_class_t qos = parse_qos(qos_name);
  const int threads = parse_threads(a, 1);
  const double seconds = a.num("seconds", 3);
  const uint64_t size = round_up(a.bytes("size", 1ull << 30), 16384);
  const size_t slice = (size / 8 / threads) & ~size_t(3);  // words per thread, multiple of 4
  if (slice == 0) die("--size too small for this many threads");

  auto* data = static_cast<uint64_t*>(aligned_alloc(16384, size));
  if (!data) die("allocation failed");
  for (size_t i = 0; i < size / 8; ++i) data[i] = i;  // fault every page in before timing

  std::vector<Slot> slots(threads);
  StartGate gate;
  std::vector<std::thread> pool;
  for (int t = 0; t < threads; ++t)
    pool.emplace_back(membw_worker, &slots[t], qos, &gate, data + (size_t)t * slice, slice);
  gate.wait_for(threads);

  const std::string th0 = thermal_now();
  const Counters c0 = snapshot();
  gate.go.store(true, std::memory_order_release);
  sleep_until_ns(c0.wall_ns + (uint64_t)(seconds * 1e9));
  gate.stop.store(true, std::memory_order_relaxed);
  for (auto& th : pool) th.join();
  const Counters d = snapshot() - c0;
  const uint64_t bytes = total_work(slots);
  free(data);

  const double gbps = (double)bytes / d.wall_ns;  // bytes per ns == GB/s
  Json()
      .s("kind", "summary")
      .s("bench", "core")
      .s("test", "membw")
      .s("qos", qos_name)
      .u("threads", threads)
      .u("size_bytes", size)
      .u("bytes", bytes)
      .n("gbps", gbps)
      .n("gbps_per_thread", gbps / threads)
      .s("cpus_seen", cpu_list(all_cpus(slots)))
      .s("thermal_before", th0)
      .s("thermal_after", thermal_now())
      .counters(d)
      .print();
  fprintf(stderr, "membw qos=%s threads=%d size=%s: %.1f GB/s\n", qos_name.c_str(), threads,
          human_bytes(size).c_str(), gbps);
  return 0;
}

// ---------------------------------------------------------------- memory latency

__attribute__((noinline)) void* chase(void* p, uint64_t steps) {
  for (uint64_t i = 0; i < steps; i += 8) {
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
  }
  return p;
}

int run_latency(const Args& a) {
  const std::string qos_name = a.str("qos", "interactive");
  set_qos(parse_qos(qos_name));  // runs on the main thread
  const uint64_t min_size = a.bytes("min", 16 << 10);
  const uint64_t max_size = a.bytes("max", 1ull << 30);
  const double per_size = a.num("per-size", 0.3);
  constexpr size_t kStride = 128;  // one node per cache line, so every load touches a new line

  char* buf = static_cast<char*>(aligned_alloc(16384, round_up(max_size, 16384)));
  if (!buf) die("allocation failed");
  std::vector<uint32_t> next;
  uint64_t rng = 42, sink = 0, cpus = 0;
  double last_ns = 0;

  for (uint64_t size = min_size; size <= max_size; size *= 2) {
    const size_t n = size / kStride;
    if (n < 2) continue;
    // Sattolo's algorithm gives a random permutation that is a single cycle,
    // so the chase visits every node before repeating and prefetchers can't guess.
    next.resize(n);
    std::iota(next.begin(), next.end(), 0u);
    for (size_t i = n - 1; i > 0; --i) std::swap(next[i], next[splitmix64(rng) % i]);
    for (size_t k = 0; k < n; ++k)
      *reinterpret_cast<void**>(buf + k * kStride) = buf + (size_t)next[k] * kStride;

    void* p = chase(buf, round_up(std::min<uint64_t>(n, 1u << 20), 8));  // warm caches and TLB
    const std::string th = thermal_now();
    const Counters c0 = snapshot();
    uint64_t steps = 0;
    do {
      p = chase(p, 1 << 16);
      steps += 1 << 16;
    } while ((double)(now_ns() - c0.wall_ns) < per_size * 1e9);
    const Counters d = snapshot() - c0;
    sink ^= reinterpret_cast<uintptr_t>(p);
    cpus |= 1ull << current_cpu();
    last_ns = (double)d.wall_ns / steps;

    Json()
        .s("kind", "point")
        .s("bench", "core")
        .s("test", "latency")
        .s("qos", qos_name)
        .u("size_bytes", size)
        .n("ns_per_load", last_ns)
        .n("cycles_per_load", (double)d.cycles / steps)
        .n("ghz", d.cpu_ns ? (double)d.cycles / d.cpu_ns : NAN)
        .n("p_cycle_share", d.cycles ? (double)d.p_cycles / d.cycles : NAN)
        .s("thermal", th)
        .print();
    fprintf(stderr, "  %10s  %7.2f ns\n", human_bytes(size).c_str(), last_ns);
  }
  free(buf);

  Json()
      .s("kind", "summary")
      .s("bench", "core")
      .s("test", "latency")
      .s("qos", qos_name)
      .u("max_size_bytes", max_size)
      .n("ns_at_max_size", last_ns)
      .s("cpus_seen", cpu_list(cpus))
      .u("sink", sink & 0xff)
      .print();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const Args a(argc, argv);
  const std::string mode = a.mode();
  if (mode == "compute") return run_compute(a, false);
  if (mode == "throttle") return run_compute(a, true);
  if (mode == "membw") return run_membw(a);
  if (mode == "latency") return run_latency(a);
  if (mode == "thermal") {
    Json().s("kind", "summary").s("thermal", thermal_now()).print();
    return 0;
  }
  fputs(kUsage, stderr);
  return 2;
}
