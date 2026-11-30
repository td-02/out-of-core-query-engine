// ssd_bench: SSD throughput, latency and commit-cost measurements on macOS.
//
//   ssd_bench prepare --file data/ssd.dat --size 4G [--force]
//   ssd_bench read    --file data/ssd.dat --pattern rand|seq --bs 4K  --threads 1 --seconds 3 [--cached]
//   ssd_bench write   --file data/ssd.dat --pattern rand|seq --bs 16K --threads 1 --seconds 3
//                     [--max-bytes 1G] [--no-flush]
//   ssd_bench sync    --file data/sync.dat --method none|fsync|barrier|fullfsync
//                     --bs 4K --threads 1 --seconds 2 [--nocache]
//
// Reads and writes are plain pread/pwrite from a pool of threads. Each thread
// keeps one I/O in flight, so --threads is the queue depth. F_NOCACHE is set
// so the OS file cache is bypassed (macOS has no O_DIRECT); pass --cached to
// see what the cache does. Every run reports bytes_written, so you can keep
// track of SSD wear.

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include "../common/pm.h"

using namespace pm;

namespace {

constexpr const char* kUsage =
    "usage:\n"
    "  ssd_bench prepare --file data/ssd.dat --size 4G [--force]\n"
    "  ssd_bench read    --file data/ssd.dat --pattern rand|seq --bs 4K --threads 1 --seconds 3 "
    "[--cached]\n"
    "  ssd_bench write   --file data/ssd.dat --pattern rand|seq --bs 16K --threads 1 --seconds 3 "
    "[--max-bytes 1G] [--no-flush]\n"
    "  ssd_bench sync    --file data/sync.dat --method none|fsync|barrier|fullfsync --bs 4K "
    "--threads 1 --seconds 2 [--nocache]\n";

constexpr uint64_t kAlign = 16384;

std::string errstr(const std::string& what) { return what + ": " + strerror(errno); }

void* alloc_aligned(size_t n) {
  void* p = nullptr;
  if (posix_memalign(&p, kAlign, round_up(n, kAlign)) != 0) die("posix_memalign failed");
  return p;
}

void fill_random(void* buf, size_t n, uint64_t seed) {
  auto* w = static_cast<uint64_t*>(buf);
  for (size_t i = 0; i < n / 8; ++i) w[i] = splitmix64(seed);
}

std::string parent_dir(const std::string& path) {
  const auto slash = path.rfind('/');
  return slash == std::string::npos ? "." : (slash == 0 ? "/" : path.substr(0, slash));
}

void ensure_parent_dir(const std::string& path) {
  const std::string dir = parent_dir(path);
  if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) die(errstr("mkdir " + dir));
}

uint64_t free_bytes(const std::string& path) {
  struct statfs s {};
  if (statfs(parent_dir(path).c_str(), &s) != 0) return UINT64_MAX;
  return (uint64_t)s.f_bavail * s.f_bsize;
}

void set_nocache(int fd, bool on) {
  if (fcntl(fd, F_NOCACHE, on ? 1 : 0) == -1) die(errstr("fcntl(F_NOCACHE)"));
}

void full_fsync(int fd) {
  if (fcntl(fd, F_FULLFSYNC) == -1) die(errstr("fcntl(F_FULLFSYNC)"));
}

void pwrite_all(int fd, const void* buf, size_t n, off_t off) {
  const char* p = static_cast<const char*>(buf);
  while (n > 0) {
    const ssize_t r = pwrite(fd, p, n, off);
    if (r < 0) {
      if (errno == EINTR) continue;
      die(errstr("pwrite"));
    }
    p += r;
    n -= (size_t)r;
    off += r;
  }
}

int parse_threads(const Args& a, int def) {
  const int t = (int)a.num("threads", def);
  if (t < 1 || t > 256) die("--threads must be between 1 and 256");
  return t;
}

// ---------------------------------------------------------------- prepare

// Writes the test file with real (non-zero, non-repeating) data. A sparse
// file would be useless: reading a hole returns zeros without touching the SSD.
int run_prepare(const Args& a) {
  const std::string path = a.str("file", "data/ssd.dat");
  constexpr uint64_t kChunk = 4ull << 20;
  const uint64_t size = a.bytes("size", 4ull << 30) / kChunk * kChunk;
  if (size == 0) die("--size must be at least 4M");

  struct stat st {};
  if (!a.flag("force") && stat(path.c_str(), &st) == 0 && (uint64_t)st.st_size >= size) {
    fprintf(stderr, "%s already holds %s; reusing it (pass --force to rewrite)\n", path.c_str(),
            human_bytes(st.st_size).c_str());
    Json()
        .s("kind", "summary")
        .s("bench", "ssd")
        .s("test", "prepare")
        .s("file", path)
        .u("size_bytes", (uint64_t)st.st_size)
        .b("skipped", true)
        .u("bytes_written", 0)
        .print();
    return 0;
  }

  ensure_parent_dir(path);
  constexpr uint64_t kHeadroom = 20ull << 30;
  if (free_bytes(path) < size + kHeadroom)
    die("not enough free space for " + human_bytes(size) + " plus 20 GiB headroom");

  const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) die(errstr("open " + path));
  set_nocache(fd, true);
  auto* buf = static_cast<uint64_t*>(alloc_aligned(kChunk));
  fill_random(buf, kChunk, 1);

  const std::string th0 = thermal_now();
  const Counters c0 = snapshot();
  for (uint64_t off = 0; off < size; off += kChunk) {
    for (size_t i = 0; i < kChunk / 8; i += 512) buf[i] = off + i;  // make every 4 KiB block unique
    pwrite_all(fd, buf, kChunk, (off_t)off);
  }
  const uint64_t written_at = now_ns();
  full_fsync(fd);
  const Counters d = snapshot() - c0;
  close(fd);
  free(buf);

  const double write_ns = (double)(written_at - c0.wall_ns);
  Json()
      .s("kind", "summary")
      .s("bench", "ssd")
      .s("test", "prepare")
      .s("file", path)
      .u("size_bytes", size)
      .b("skipped", false)
      .u("bytes_written", size)
      .n("gbps", size / write_ns)
      .n("gbps_with_flush", (double)size / d.wall_ns)
      .n("flush_ms", (c0.wall_ns + d.wall_ns - written_at) / 1e6)
      .s("thermal_before", th0)
      .s("thermal_after", thermal_now())
      .counters(d)
      .print();
  fprintf(stderr, "prepared %s: sequential write %.2f GB/s (%.2f GB/s including the final flush)\n",
          human_bytes(size).c_str(), size / write_ns, (double)size / d.wall_ns);
  return 0;
}

// ---------------------------------------------------------------- read / write

struct alignas(128) IoSlot {
  uint64_t ops = 0, bytes = 0, end_ns = 0, cpus = 0;
  std::vector<uint32_t> lat_ns;
};

struct IoPlan {
  int fd = -1;
  bool write = false;
  bool random = true;
  uint64_t bs = 4096;
  uint64_t nblocks = 0;
  qos_class_t qos = QOS_CLASS_USER_INTERACTIVE;
  std::atomic<uint64_t> next_block{0};       // shared cursor for --pattern seq
  std::atomic<int64_t> budget{INT64_MAX};    // bytes left to write
  StartGate gate;
};

void io_worker(IoPlan* plan, IoSlot* slot, uint64_t seed) {
  set_qos(plan->qos);
  void* buf = alloc_aligned(plan->bs);
  fill_random(buf, plan->bs, seed);
  slot->lat_ns.reserve(1 << 18);
  uint64_t rng = seed * 0x9E3779B97F4A7C15ull + 1;
  plan->gate.arrive_and_wait();

  while (!plan->gate.stop.load(std::memory_order_relaxed)) {
    if (plan->write &&
        plan->budget.fetch_sub((int64_t)plan->bs, std::memory_order_relaxed) < (int64_t)plan->bs)
      break;
    const uint64_t blk = plan->random
                             ? splitmix64(rng) % plan->nblocks
                             : plan->next_block.fetch_add(1, std::memory_order_relaxed) % plan->nblocks;
    const off_t off = (off_t)(blk * plan->bs);
    if (plan->write) static_cast<uint64_t*>(buf)[0] = rng ^ blk;

    const uint64_t t0 = now_ns();
    const ssize_t r = plan->write ? pwrite(plan->fd, buf, plan->bs, off)
                                  : pread(plan->fd, buf, plan->bs, off);
    const uint64_t t1 = now_ns();
    if (r != (ssize_t)plan->bs)
      die(r < 0 ? errstr(plan->write ? "pwrite" : "pread") : "short read/write");

    slot->lat_ns.push_back((uint32_t)std::min<uint64_t>(t1 - t0, UINT32_MAX));
    ++slot->ops;
    slot->bytes += plan->bs;
    if ((slot->ops & 255) == 0) slot->cpus |= 1ull << current_cpu();
  }
  slot->cpus |= 1ull << current_cpu();
  slot->end_ns = now_ns();
  free(buf);
}

int run_io(const Args& a, bool write) {
  const std::string path = a.str("file", "data/ssd.dat");
  const std::string pattern = a.str("pattern", "rand");
  if (pattern != "rand" && pattern != "seq") die("--pattern must be rand or seq");
  const uint64_t bs = a.bytes("bs", write ? 16384 : 4096);
  if (bs == 0 || bs % 4096 != 0) die("--bs must be a multiple of 4K");
  const int threads = parse_threads(a, 1);
  const double seconds = a.num("seconds", 3);
  const bool cached = a.flag("cached");
  const std::string qos_name = a.str("qos", "interactive");

  const int fd = open(path.c_str(), write ? O_RDWR : O_RDONLY);
  if (fd < 0) die(errstr("open " + path) + " (run `ssd_bench prepare` first)");
  struct stat st {};
  if (fstat(fd, &st) != 0) die(errstr("fstat"));
  set_nocache(fd, !cached);

  IoPlan plan;
  plan.fd = fd;
  plan.write = write;
  plan.random = pattern == "rand";
  plan.bs = bs;
  plan.nblocks = (uint64_t)st.st_size / bs;
  plan.qos = parse_qos(qos_name);
  if (plan.nblocks == 0) die(path + " is smaller than one block");
  if (write) plan.budget.store((int64_t)a.bytes("max-bytes", 1ull << 30));

  std::vector<IoSlot> slots(threads);
  std::vector<std::thread> pool;
  for (int t = 0; t < threads; ++t) pool.emplace_back(io_worker, &plan, &slots[t], (uint64_t)t + 1);
  plan.gate.wait_for(threads);

  const std::string th0 = thermal_now();
  const Counters c0 = snapshot();
  plan.gate.go.store(true, std::memory_order_release);
  const uint64_t deadline = c0.wall_ns + (uint64_t)(seconds * 1e9);
  while (now_ns() < deadline) {  // stop at the time limit, or when writers use up the budget
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (write && plan.budget.load(std::memory_order_relaxed) <= 0) break;
  }
  plan.gate.stop.store(true, std::memory_order_relaxed);
  for (auto& th : pool) th.join();
  const Counters d = snapshot() - c0;

  uint64_t ops = 0, bytes = 0, end = c0.wall_ns, cpus = 0;
  std::vector<uint32_t> lat;
  for (auto& s : slots) {
    ops += s.ops;
    bytes += s.bytes;
    end = std::max(end, s.end_ns);
    cpus |= s.cpus;
  }
  lat.reserve(ops);
  for (auto& s : slots) lat.insert(lat.end(), s.lat_ns.begin(), s.lat_ns.end());
  const LatencySummary l = summarize_latency_ns(lat);
  const double window_ns = (double)(end - c0.wall_ns);

  double flush_ms = 0;
  if (write && !a.flag("no-flush")) {
    const uint64_t t0 = now_ns();
    full_fsync(fd);
    flush_ms = (now_ns() - t0) / 1e6;
  }
  close(fd);

  const double gbps = bytes / window_ns;
  Json j;
  j.s("kind", "summary")
      .s("bench", "ssd")
      .s("test", write ? "write" : "read")
      .s("pattern", pattern)
      .u("bs", bs)
      .u("threads", threads)
      .s("qos", qos_name)
      .b("cached", cached)
      .s("file", path)
      .u("file_bytes", (uint64_t)st.st_size)
      .u("ops", ops)
      .u("bytes", bytes)
      .n("gbps", gbps)
      .n("kiops", ops / window_ns * 1e6)
      .latency(l)
      .u("bytes_written", write ? bytes : 0)
      .n("cycles_per_kib", bytes ? (double)d.cycles / (bytes / 1024.0) : NAN)
      .s("cpus_seen", cpu_list(cpus));
  if (write) j.n("flush_ms", flush_ms).n("gbps_with_flush", bytes / (window_ns + flush_ms * 1e6));
  j.s("thermal_before", th0).s("thermal_after", thermal_now()).counters(d).print();

  fprintf(stderr, "%s %s bs=%s threads=%d: %.2f GB/s, %.0f k IOPS, p50 %.0f us, p99 %.0f us\n",
          write ? "write" : "read", pattern.c_str(), human_bytes(bs).c_str(), threads, gbps,
          ops / window_ns * 1e6, l.p50_us, l.p99_us);
  return 0;
}

// ---------------------------------------------------------------- commit latency

enum class SyncMethod { None, Fsync, Barrier, Full };

SyncMethod parse_method(const std::string& s) {
  if (s == "none") return SyncMethod::None;
  if (s == "fsync") return SyncMethod::Fsync;
  if (s == "barrier") return SyncMethod::Barrier;
  if (s == "fullfsync") return SyncMethod::Full;
  die("--method must be none, fsync, barrier or fullfsync");
}

struct SyncPlan {
  std::string path;
  SyncMethod method = SyncMethod::Fsync;
  uint64_t bs = 4096;
  uint64_t region = 16ull << 20;  // each thread cycles through its own 16 MiB slice
  bool nocache = false;
  qos_class_t qos = QOS_CLASS_USER_INTERACTIVE;
  StartGate gate;
};

// One "commit" = write one block, then make it durable with the chosen method.
void sync_worker(SyncPlan* plan, IoSlot* slot, int index) {
  set_qos(plan->qos);
  const int fd = open(plan->path.c_str(), O_RDWR);
  if (fd < 0) die(errstr("open " + plan->path));
  if (plan->nocache) set_nocache(fd, true);
  auto* buf = static_cast<uint64_t*>(alloc_aligned(plan->bs));
  fill_random(buf, plan->bs, (uint64_t)index + 7);
  const uint64_t base = (uint64_t)index * plan->region;
  slot->lat_ns.reserve(1 << 16);
  plan->gate.arrive_and_wait();

  for (uint64_t i = 0; !plan->gate.stop.load(std::memory_order_relaxed); ++i) {
    const off_t off = (off_t)(base + (i * plan->bs) % plan->region);
    buf[0] = i;
    const uint64_t t0 = now_ns();
    pwrite_all(fd, buf, plan->bs, off);
    int rc = 0;
    switch (plan->method) {
      case SyncMethod::None: break;
      case SyncMethod::Fsync: rc = fsync(fd); break;
      case SyncMethod::Barrier: rc = fcntl(fd, F_BARRIERFSYNC); break;
      case SyncMethod::Full: rc = fcntl(fd, F_FULLFSYNC); break;
    }
    const uint64_t t1 = now_ns();
    if (rc == -1) die(errstr("sync"));
    slot->lat_ns.push_back((uint32_t)std::min<uint64_t>(t1 - t0, UINT32_MAX));
    ++slot->ops;
    slot->bytes += plan->bs;
  }
  slot->end_ns = now_ns();
  close(fd);
  free(buf);
}

int run_sync(const Args& a) {
  SyncPlan plan;
  plan.path = a.str("file", "data/sync.dat");
  const std::string method_name = a.str("method", "fsync");
  plan.method = parse_method(method_name);
  plan.bs = a.bytes("bs", 4096);
  plan.nocache = a.flag("nocache");
  const std::string qos_name = a.str("qos", "interactive");
  plan.qos = parse_qos(qos_name);
  const int threads = parse_threads(a, 1);
  const double seconds = a.num("seconds", 2);
  if (plan.bs == 0 || plan.bs % 4096 != 0 || plan.bs > plan.region) die("bad --bs");

  // Pre-allocate the file so the test measures commits, not block allocation.
  uint64_t prealloc_bytes = 0;
  const uint64_t need = (uint64_t)threads * plan.region;
  struct stat st {};
  if (stat(plan.path.c_str(), &st) != 0 || (uint64_t)st.st_size < need) {
    ensure_parent_dir(plan.path);
    const int fd = open(plan.path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0) die(errstr("open " + plan.path));
    constexpr uint64_t kChunk = 1ull << 20;
    void* zeros = alloc_aligned(kChunk);
    memset(zeros, 0, kChunk);
    for (uint64_t off = 0; off < need; off += kChunk) pwrite_all(fd, zeros, kChunk, (off_t)off);
    full_fsync(fd);
    close(fd);
    free(zeros);
    prealloc_bytes = need;
  }

  std::vector<IoSlot> slots(threads);
  std::vector<std::thread> pool;
  for (int t = 0; t < threads; ++t) pool.emplace_back(sync_worker, &plan, &slots[t], t);
  plan.gate.wait_for(threads);

  const std::string th0 = thermal_now();
  const Counters c0 = snapshot();
  plan.gate.go.store(true, std::memory_order_release);
  sleep_until_ns(c0.wall_ns + (uint64_t)(seconds * 1e9));
  plan.gate.stop.store(true, std::memory_order_relaxed);
  for (auto& th : pool) th.join();
  const Counters d = snapshot() - c0;

  uint64_t ops = 0, bytes = 0, end = c0.wall_ns;
  std::vector<uint32_t> lat;
  for (auto& s : slots) {
    ops += s.ops;
    bytes += s.bytes;
    end = std::max(end, s.end_ns);
    lat.insert(lat.end(), s.lat_ns.begin(), s.lat_ns.end());
  }
  const LatencySummary l = summarize_latency_ns(lat);
  const double window_ns = (double)(end - c0.wall_ns);
  // Without a sync, rewrites of the same region are absorbed by the OS cache;
  // at most one copy of each thread's region ever reaches the drive.
  const uint64_t device_bytes = plan.method == SyncMethod::None ? std::min(bytes, need) : bytes;

  Json()
      .s("kind", "summary")
      .s("bench", "ssd")
      .s("test", "sync")
      .s("method", method_name)
      .u("threads", threads)
      .u("bs", plan.bs)
      .b("nocache", plan.nocache)
      .s("file", plan.path)
      .u("commits", ops)
      .n("commits_per_s", ops / window_ns * 1e9)
      .latency(l)
      .u("app_bytes", bytes)
      .u("bytes_written", device_bytes + prealloc_bytes)
      .s("thermal_before", th0)
      .s("thermal_after", thermal_now())
      .counters(d)
      .print();
  fprintf(stderr, "sync %s threads=%d: %.0f commits/s, p50 %.0f us, p99 %.0f us, max %.1f ms\n",
          method_name.c_str(), threads, ops / window_ns * 1e9, l.p50_us, l.p99_us, l.max_us / 1e3);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const Args a(argc, argv, {"force", "cached", "no-flush", "nocache"});
  const std::string mode = a.mode();
  if (mode == "prepare") return run_prepare(a);
  if (mode == "read") return run_io(a, false);
  if (mode == "write") return run_io(a, true);
  if (mode == "sync") return run_sync(a);
  fputs(kUsage, stderr);
  return 2;
}
