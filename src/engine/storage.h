#pragma once
// Column storage for Phase 1: whole columns read into memory.
//
// scripts/make_tpch.py writes one directory per table with a _table.txt
// ("rows N", then "<column> <type> [scale]" per line) and one file per column:
//   i32 / i64  integers            date   int32 days since 1970-01-01
//   dec        int64 = value*10^s  char   uint8
//   dict8      uint8 codes into <column>.dict
//   str        bytes in <column>.bin, uint64 offsets in <column>.off
// Decimals stay exact integers so results match DuckDB to the last digit.

#include <fcntl.h>
#include <unistd.h>

#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "../common/pm.h"

namespace eng {

enum class Type { I32, I64, Dec, Date, Char, Dict8, Str };

inline Type parse_type(const std::string& s) {
  if (s == "i32") return Type::I32;
  if (s == "i64") return Type::I64;
  if (s == "dec") return Type::Dec;
  if (s == "date") return Type::Date;
  if (s == "char") return Type::Char;
  if (s == "dict8") return Type::Dict8;
  if (s == "str") return Type::Str;
  pm::die("unknown column type '" + s + "'");
}

inline size_t type_width(Type t) {
  switch (t) {
    case Type::I32: case Type::Date: return 4;
    case Type::I64: case Type::Dec: return 8;
    case Type::Char: case Type::Dict8: return 1;
    case Type::Str: return 0;
  }
  return 0;
}

struct Column {
  std::string name;
  Type type = Type::I64;
  int scale = 0;                   // Dec only
  const void* data = nullptr;      // values; for Str, the concatenated bytes
  const uint64_t* offsets = nullptr;  // Str: rows + 1 offsets into data
  std::vector<std::string> dict;   // Dict8: code -> value

  template <class T>
  const T* as() const { return static_cast<const T*>(data); }
  std::string_view str(uint64_t row) const {
    const char* p = static_cast<const char*>(data);
    return {p + offsets[row], (size_t)(offsets[row + 1] - offsets[row])};
  }
};

struct Table {
  std::string name, dir;
  uint64_t rows = 0;
  std::map<std::string, std::pair<Type, int>> schema;  // every column on disk
  std::map<std::string, Column> cols;                   // the ones loaded

  const Column& col(const std::string& c) const {
    auto it = cols.find(c);
    if (it == cols.end()) pm::die(name + "." + c + " was not loaded; add it to the query's inputs");
    return it->second;
  }
};

class Database {
 public:
  explicit Database(std::string dir) : dir_(std::move(dir)) {
    if (access((dir_ + "/_done").c_str(), F_OK) != 0)
      pm::die(dir_ + " has no converted data; run scripts/make_tpch.py first");
  }

  // Reads the listed columns into memory, skipping any already loaded.
  // Returns the number of bytes read.
  uint64_t load(const std::string& table, const std::vector<std::string>& names) {
    Table& t = open_table(table);
    uint64_t total = 0;
    for (const auto& c : names) {
      if (t.cols.count(c)) continue;
      auto it = t.schema.find(c);
      if (it == t.schema.end()) pm::die(table + " has no column " + c);
      Column col;
      col.name = c;
      col.type = it->second.first;
      col.scale = it->second.second;
      const std::string base = t.dir + "/" + c;
      if (col.type == Type::Str) {
        col.offsets = static_cast<const uint64_t*>(read_file(base + ".off", (t.rows + 1) * 8, total));
        col.data = read_file(base + ".bin", col.offsets[t.rows], total);
      } else {
        col.data = read_file(base + ".bin", t.rows * type_width(col.type), total);
      }
      if (col.type == Type::Dict8) {
        std::ifstream in(base + ".dict");
        for (std::string line; std::getline(in, line);) col.dict.push_back(line);
      }
      t.cols.emplace(c, std::move(col));
    }
    return total;
  }

  const Table& table(const std::string& name) const {
    auto it = tables_.find(name);
    if (it == tables_.end()) pm::die("table " + name + " was not loaded");
    return it->second;
  }

  const std::string& dir() const { return dir_; }

 private:
  struct Free {
    void operator()(void* p) const { free(p); }
  };

  Table& open_table(const std::string& name) {
    auto it = tables_.find(name);
    if (it != tables_.end()) return it->second;
    Table t;
    t.name = name;
    t.dir = dir_ + "/" + name;
    std::ifstream in(t.dir + "/_table.txt");
    if (!in) pm::die("can't read " + t.dir + "/_table.txt");
    std::string line, word;
    while (std::getline(in, line)) {
      std::istringstream ls(line);
      std::string a, b;
      int scale = 0;
      ls >> a >> b >> scale;
      if (a == "rows") t.rows = std::stoull(b);
      else if (!a.empty()) t.schema[a] = {parse_type(b), scale};
    }
    return tables_.emplace(name, std::move(t)).first->second;
  }

  // Whole file into a page-aligned buffer the Database owns.
  const void* read_file(const std::string& path, uint64_t expect, uint64_t& total) {
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) pm::die("can't open " + path);
    const off_t size = lseek(fd, 0, SEEK_END);
    if ((uint64_t)size != expect)
      pm::die(path + " is " + std::to_string(size) + " bytes, expected " + std::to_string(expect));
    void* buf = nullptr;
    if (posix_memalign(&buf, 16384, std::max<uint64_t>(expect, 1)) != 0) pm::die("out of memory");
    for (uint64_t done = 0; done < expect;) {
      const ssize_t n = pread(fd, (char*)buf + done, std::min<uint64_t>(expect - done, 64 << 20), done);
      if (n <= 0) pm::die("read failed: " + path);
      done += n;
    }
    close(fd);
    buffers_.emplace_back(buf);
    total += expect;
    return buf;
  }

  std::string dir_;
  std::map<std::string, Table> tables_;
  std::vector<std::unique_ptr<void, Free>> buffers_;
};

// ---------------------------------------------------------------- dates and decimals

// Days since 1970-01-01 <-> civil date (Howard Hinnant's algorithms).
constexpr int32_t days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int)doe - 719468;
}

inline std::string format_date(int32_t z) {
  z += 719468;
  const int era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = (unsigned)(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  const unsigned d = doy - (153 * mp + 2) / 5 + 1;
  const unsigned m = mp < 10 ? mp + 3 : mp - 9;
  const int y = (int)yoe + era * 400 + (m <= 2);
  char buf[16];
  snprintf(buf, sizeof buf, "%04d-%02u-%02u", y, m, d);
  return buf;
}

// Exact decimal text for an integer holding value * 10^scale.
inline std::string format_dec(__int128 v, int scale) {
  const bool neg = v < 0;
  unsigned __int128 u = neg ? -(unsigned __int128)v : (unsigned __int128)v;
  std::string digits;
  do {
    digits.insert(digits.begin(), char('0' + (int)(u % 10)));
    u /= 10;
  } while (u);
  if (scale > 0) {
    if ((int)digits.size() <= scale) digits.insert(0, scale + 1 - digits.size(), '0');
    digits.insert(digits.size() - scale, ".");
  }
  return neg ? "-" + digits : digits;
}

inline std::string format_double(double v) {
  char buf[40];
  snprintf(buf, sizeof buf, "%.17g", v);
  return buf;
}

}  // namespace eng
