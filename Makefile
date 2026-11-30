# Phase 0 benchmarks. `make` builds everything into bin/.
CXX      := clang++
ARCH     ?= -mcpu=native
CXXFLAGS := -std=c++20 -O3 -g $(ARCH) -Wall -Wextra -Wno-unused-parameter
LDLIBS   := -framework Foundation

HEADERS := src/common/pm.h
THERMAL := build/thermal.o
BENCHES := bin/core_bench bin/ssd_bench

all: $(BENCHES)

build/thermal.o: src/common/thermal.mm | build
	$(CXX) $(CXXFLAGS) -x objective-c++ -c $< -o $@

bin/%: src/bench/%.cpp $(HEADERS) $(THERMAL) | bin
	$(CXX) $(CXXFLAGS) $< $(THERMAL) $(LDLIBS) -o $@

bin build:
	mkdir -p $@

clean:
	rm -rf bin build

.PHONY: all clean
