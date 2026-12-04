# `make` builds the Phase 0 benchmarks and the engine into bin/.
CXX      := clang++
ARCH     ?= -mcpu=native
CXXFLAGS := -std=c++20 -O3 -g $(ARCH) -Wall -Wextra -Wno-unused-parameter
LDLIBS   := -framework Foundation

HEADERS := src/common/pm.h
THERMAL := build/thermal.o
BENCHES := bin/core_bench bin/ssd_bench
ENGINE_SRC := $(wildcard src/engine/*.cpp)
ENGINE_HDR := $(wildcard src/engine/*.h)

all: $(BENCHES) bin/engine build/libpm.dylib

bin/engine: $(ENGINE_SRC) $(ENGINE_HDR) $(HEADERS) $(THERMAL) | bin
	$(CXX) $(CXXFLAGS) $(ENGINE_SRC) $(THERMAL) $(LDLIBS) -o $@

# Counters for Python scripts (scripts/duckdb_query.py).
build/libpm.dylib: src/common/pm_capi.cpp $(HEADERS) $(THERMAL) | build
	$(CXX) $(CXXFLAGS) -dynamiclib $< $(THERMAL) $(LDLIBS) -o $@

build/thermal.o: src/common/thermal.mm | build
	$(CXX) $(CXXFLAGS) -x objective-c++ -c $< -o $@

bin/%: src/bench/%.cpp $(HEADERS) $(THERMAL) | bin
	$(CXX) $(CXXFLAGS) $< $(THERMAL) $(LDLIBS) -o $@

bin build:
	mkdir -p $@

clean:
	rm -rf bin build

.PHONY: all clean
