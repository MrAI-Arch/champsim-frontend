CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -Wpedantic

.PHONY: build test smoke clean

build: build/tc_offline build/path_profile

build/tc_offline: tools/tc_offline.cpp tools/trace_common.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $<

build/path_profile: tools/path_profile.cpp tools/trace_common.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $<

test: build
	OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 python3 -m unittest discover -s tests -v

smoke: build
	mkdir -p results/smoke
	python3 scripts/gen_test_trace.py loop results/smoke/loop.trace.gz --n 2000 --gzip
	build/tc_offline --trace results/smoke/loop.trace.gz --out results/smoke/loop --warmup 2000 --max-instr 20000

clean:
	rm -f build/tc_offline build/path_profile
