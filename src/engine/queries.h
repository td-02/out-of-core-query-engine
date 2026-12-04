#pragma once
// Hand-written plans for TPC-H queries. Each query lists the columns it reads,
// so main() can load them before timing starts.

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "exec.h"
#include "storage.h"

namespace eng {

struct QuerySpec {
  std::string name;
  std::vector<std::pair<std::string, std::vector<std::string>>> inputs;  // table -> columns
  std::function<Result(const Database&, const ExecConfig&, QueryStats&)> run;
};

QuerySpec q1_spec();

inline std::vector<QuerySpec> all_queries() { return {q1_spec()}; }

}  // namespace eng
