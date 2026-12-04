#pragma once
// Execution core: vectors, selection vectors, morsel-driven parallelism.
//
// Data flows through operators one vector (kVectorSize rows) at a time. A filter
// doesn't copy rows; it writes a selection vector: the positions within the
// vector that passed. Later primitives read inputs through that selection and
// write dense outputs (position k = k-th selected row).
//
// Parallelism is morsel-driven (Leis et al., SIGMOD 2014): workers pull fixed-size
// row ranges from one shared counter until none are left. Nothing is assigned up
// front, so faster cores (P cores, or cooler ones) simply take more morsels.

#include <sys/sysctl.h>

#include <algorithm>
#include <atomic>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "../common/pm.h"

namespace eng {

constexpr uint32_t kVectorSize = 2048;
using sel_t = uint16_t;
static_assert(kVectorSize <= 65536, "sel_t must index a whole vector");

// Allocator whose blocks start on and fill whole 128-byte cache lines, so small
// per-worker arrays (accumulators, hash slots) never share a line with another
// worker's data. Without it, two workers' 32-byte accumulator arrays can land in
// one line and every update bounces it between cores (false sharing).
template <class T>
struct LineAllocator {
  using value_type = T;
  LineAllocator() = default;
  template <class U>
  LineAllocator(const LineAllocator<U>&) {}
  T* allocate(size_t n) {
    const size_t bytes = (n * sizeof(T) + 127) / 128 * 128;
    return static_cast<T*>(::operator new(bytes, std::align_val_t{128}));
  }
  void deallocate(T* p, size_t) { ::operator delete(p, std::align_val_t{128}); }
  template <class U>
  bool operator==(const LineAllocator<U>&) const { return true; }
};
template <class T>
using lvec = std::vector<T, LineAllocator<T>>;

struct ExecConfig {
  int threads = 1;
  std::string qos = "inherit";  // "inherit" leaves worker threads at the OS default
  uint64_t morsel_rows = 1 << 16;
};

// On this machine CPUs 0..E-1 are efficiency cores and the rest are performance
// cores (checked in Phase 0 with QoS steering and the P-cycle counter).
inline bool is_p_core(unsigned cpu) {
  static const unsigned n_e = [] {
    int v = 0;
    size_t len = sizeof v;
    return sysctlbyname("hw.perflevel1.logicalcpu", &v, &len, nullptr, 0) == 0 ? (unsigned)v : 0u;
  }();
  return cpu >= n_e;
}

struct WorkerStats {
  uint64_t rows = 0, morsels = 0;
  uint64_t p_morsels = 0;  // morsels that started on a P core
};

struct alignas(128) PaddedStats {
  WorkerStats s;
};

// Runs fn(worker, begin, end) over [0, rows) in morsels on cfg.threads new threads.
template <class Fn>
std::vector<WorkerStats> run_morsels(const ExecConfig& cfg, uint64_t rows, Fn&& fn) {
  std::atomic<uint64_t> next{0};
  std::vector<PaddedStats> stats(cfg.threads);
  auto body = [&](int w) {
    if (cfg.qos != "inherit") pm::set_qos(pm::parse_qos(cfg.qos));
    WorkerStats local;
    for (;;) {
      const uint64_t b = next.fetch_add(cfg.morsel_rows, std::memory_order_relaxed);
      if (b >= rows) break;
      const uint64_t e = std::min(rows, b + cfg.morsel_rows);
      local.p_morsels += is_p_core(pm::current_cpu());
      fn(w, b, e);
      local.rows += e - b;
      ++local.morsels;
    }
    stats[w].s = local;
  };
  std::vector<std::thread> pool;
  pool.reserve(cfg.threads);
  for (int w = 0; w < cfg.threads; ++w) pool.emplace_back(body, w);
  for (auto& t : pool) t.join();
  std::vector<WorkerStats> out;
  for (const auto& p : stats) out.push_back(p.s);
  return out;
}

// ---------------------------------------------------------------- primitives
//
// Each primitive is one tight loop over a vector. Inputs are read through an
// index functor: Flat for dense temporaries, Sel for base columns filtered by a
// selection vector.

struct Flat {
  uint32_t operator()(uint32_t k) const { return k; }
};
struct Sel {
  const sel_t* s;
  uint32_t operator()(uint32_t k) const { return s[k]; }
};

// Positions i < n with col[i] <= bound. Branch-free: always writes, advances on match.
template <class T>
uint32_t select_le(const T* col, uint32_t n, T bound, sel_t* out) {
  uint32_t m = 0;
  for (uint32_t i = 0; i < n; ++i) {
    out[m] = (sel_t)i;
    m += col[i] <= bound;
  }
  return m;
}

// out[k] = a[ia(k)] * (one - b[ib(k)])   e.g. price * (1 - discount) in fixed point
template <class IA, class IB>
void mul_one_minus(const int64_t* a, IA ia, const int64_t* b, IB ib, int64_t one, uint32_t m, int64_t* out) {
  for (uint32_t k = 0; k < m; ++k) out[k] = a[ia(k)] * (one - b[ib(k)]);
}

// out[k] = a[ia(k)] * (one + b[ib(k)])
template <class IA, class IB>
void mul_one_plus(const int64_t* a, IA ia, const int64_t* b, IB ib, int64_t one, uint32_t m, int64_t* out) {
  for (uint32_t k = 0; k < m; ++k) out[k] = a[ia(k)] * (one + b[ib(k)]);
}

// out[k] = (a << 8) | b for two one-byte columns: a two-column group key.
template <class I>
void pack_u8_pair(const uint8_t* a, const uint8_t* b, I ix, uint32_t m, uint64_t* out) {
  for (uint32_t k = 0; k < m; ++k) out[k] = (uint64_t)a[ix(k)] << 8 | b[ix(k)];
}

// acc[gid[k]] += col[ix(k)]
template <class I, class T, class Acc>
void agg_sum(const T* col, I ix, const uint32_t* gid, uint32_t m, Acc* acc) {
  for (uint32_t k = 0; k < m; ++k) acc[gid[k]] += (Acc)col[ix(k)];
}

template <class Acc>
void agg_count(const uint32_t* gid, uint32_t m, Acc* acc) {
  for (uint32_t k = 0; k < m; ++k) acc[gid[k]] += 1;
}

// ---------------------------------------------------------------- group table

// Maps 64-bit group keys to dense group ids 0, 1, 2, ... in order of first
// appearance. Open addressing with linear probing; Fibonacci hashing picks the
// home slot from the top bits of key * 2^64/phi. Multi-column keys are packed
// into one uint64 by the query plan.
class GroupTable {
 public:
  explicit GroupTable(uint32_t capacity = 64) { reset(capacity); }

  // gid[k] = group id of keys[k], inserting new keys.
  void find_or_insert(const uint64_t* keys, uint32_t n, uint32_t* gid) {
    for (uint32_t k = 0; k < n; ++k) {
      if ((keys_.size() + 1) * 2 > slots_.size()) grow();
      const uint64_t key = keys[k];
      for (uint64_t i = home(key);; i = (i + 1) & mask_) {
        Slot& s = slots_[i];
        if (s.gid == kEmpty) {
          s.key = key;
          s.gid = (uint32_t)keys_.size();
          keys_.push_back(key);
          gid[k] = s.gid;
          break;
        }
        if (s.key == key) {
          gid[k] = s.gid;
          break;
        }
      }
    }
  }

  uint32_t size() const { return (uint32_t)keys_.size(); }
  uint64_t key(uint32_t gid) const { return keys_[gid]; }

 private:
  static constexpr uint32_t kEmpty = UINT32_MAX;
  struct Slot {
    uint64_t key;
    uint32_t gid;
  };

  uint64_t home(uint64_t key) const { return (key * 0x9E3779B97F4A7C15ull) >> shift_; }

  void reset(uint32_t capacity) {
    uint32_t bits = 1;
    while ((1ull << bits) < capacity) ++bits;
    slots_.assign(1ull << bits, Slot{0, kEmpty});
    mask_ = (1ull << bits) - 1;
    shift_ = 64 - bits;
  }

  void grow() {
    lvec<uint64_t> old = std::move(keys_);
    keys_.clear();
    reset((uint32_t)slots_.size() * 2);
    std::vector<uint32_t> ignored(old.size());
    find_or_insert(old.data(), (uint32_t)old.size(), ignored.data());  // keeps id order
  }

  lvec<Slot> slots_;
  lvec<uint64_t> keys_;  // group id -> key
  uint64_t mask_ = 0;
  int shift_ = 64;
};

// ---------------------------------------------------------------- results

struct Result {
  std::vector<std::string> header;
  std::vector<std::vector<std::string>> rows;
};

struct QueryStats {
  uint64_t rows_scanned = 0;
  std::vector<WorkerStats> workers;
};

}  // namespace eng
