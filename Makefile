# One-command entry points. See README "Quick start".
SHELL := /bin/bash
JOBS ?= $(shell (sysctl -n hw.physicalcpu 2>/dev/null || nproc) )
PY := .venv/bin/python -I
# Apple clang's sanitizer runtimes are broken on macOS 26 (ADR-013); use Homebrew LLVM when present.
SAN_CXX := $(shell test -x /opt/homebrew/opt/llvm/bin/clang++ && echo -DCMAKE_CXX_COMPILER=/opt/homebrew/opt/llvm/bin/clang++)
PROFILE ?= configs/profiles/smoke_sift100k.json
EXPERIMENTS := rq1_main rq1_careful rq1_workloads rq2_debt rq3_trigger rq4_workers rq5_routing

.PHONY: build test tsan asan data data-deep venv smoke static delete-check plots readme format clean

build:
	cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
	cmake --build build -j $(JOBS)

test: build
	cd build && ctest --output-on-failure -j 4

tsan:
	cmake -S . -B build-tsan -DBGR_TSAN=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo $(SAN_CXX)
	cmake --build build-tsan -j $(JOBS)
	./build-tsan/bgr_tests
	./build-tsan/bgr_stress --seconds 60 --n 5000 --trigger every_delete
	./build-tsan/bgr_stress --seconds 60 --n 5000 --trigger indegree
	./build-tsan/bgr_stress --seconds 60 --n 5000 --trigger backlog

asan:
	cmake -S . -B build-asan -DBGR_ASAN=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo $(SAN_CXX)
	cmake --build build-asan -j $(JOBS)
	./build-asan/bgr_tests
	./build-asan/bgr_stress --seconds 30 --n 5000

venv: .venv/bin/python
.venv/bin/python: requirements.txt
	python3 -m venv .venv
	.venv/bin/pip install -q -r requirements.txt
	touch .venv/bin/python

data:
	python3 -I scripts/download_data.py sift10k sift1m

data-deep:
	python3 -I scripts/download_data.py deep1m

# Phase 1 check: static SIFT1M recall/QPS sweep.
static: build
	./build/bgr_static --base data/sift1m/base.fvecs --queries data/sift1m/query.fvecs \
	  --gt data/sift1m/groundtruth.ivecs --name static_sift1m --index-cache data/indexes/static_sift1m.idx

# Phase 2 check: delete 10% of SIFT100K under each policy vs lazy-only and rebuild.
delete-check: build
	./build/bgr_delete_check --base data/sift1m/base.fvecs --max-base 100000 \
	  --queries data/sift1m/query.fvecs --name delete10_sift100k

# All experiments at the smoke profile, then plots and README tables.
smoke: build venv
	@for e in $(EXPERIMENTS); do \
	  $(PY) scripts/run_experiments.py --profile $(PROFILE) --experiment configs/experiments/$$e.json || exit 1; \
	done
	$(MAKE) readme

plots: venv
	@for e in $(EXPERIMENTS); do \
	  $(PY) scripts/run_experiments.py --profile $(PROFILE) --experiment configs/experiments/$$e.json --plots-only; \
	done

readme: venv
	$(PY) scripts/plot_results.py readme

format:
	clang-format -i src/bgr/*.h src/bgr/*.cpp src/bgr/*/*.h src/bgr/*/*.cpp tools/*.cpp tools/*.h tests/*.cpp tests/*.h

clean:
	rm -rf build build-tsan build-asan
