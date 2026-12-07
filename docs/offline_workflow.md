# Historical offline workflow

This workspace implements round one of [三步走实施方案.md](../三步走实施方案.md):
C++17 committed-trace replay comparing **1-taken, 2-taken, and ideal trace-cache
instruction supply**. Results are perfect-prediction supply bounds, not simulated
core IPC. The original implementation plan is retained unchanged.

## Current scope

Work is restricted to the original eight SPEC CPU2026 workloads: cactus,
omnetpp, cpython, llvm, cppcheck, gem5, flightdm, and ns3. The priority is now
the timing simulator. The C++ offline tools are under `tools/`; the new
decoupled ChampSim frontend and finite Jcache are under `simulator/`.
See [the simulator model and validation guide](../simulator/FRONTEND.md).
The validated simulator binary is `simulator/bin/frontend_w16`; its report,
source/binary snapshot and completion receipt are in `results/simulator/`.

The expanded-suite campaign has been stopped at the user's request. Its
submitted jobs were cancelled and its existing artifacts remain under
`results/spec26_expanded/`; see `SCOPE_CHANGE.json` there. Do not restart or
expand that campaign without a new user instruction.

## Build and validate

```bash
make build
make test
make smoke
```

Requirements: GCC with C++17, Python 3.9+, gzip, xz, and Slurm for full runs.
Python handles metadata, submission, and reports; all instruction replay and
per-point statistics execute in C++. Optional PNG plotting:

```bash
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
```

Small local tasks must stay within **4 cores and 16GB aggregate memory**. For
example, on this host:

```bash
taskset -c 0-3 prlimit --as=17179869184 -- make test
```

## Analyze one trace

```bash
build/tc_offline --trace /absolute/path/region.champsimtrace.gz \
  --register-map /absolute/path/registers.tsv \
  --out results/example --warmup 100000000 --max-instr 99900000 \
  --width 16 --max-taken 5 --delta 0 --P 2
```

Use that point's `simulation_parameters.json`; early intervals may have zero
warmup. The reader accepts uncompressed 64-byte ChampSim records, gzip, and xz.
SPEC26 reserves SP/FLAGS/IP IDs 6/25/26; other IDs are per-recording. The analyzer
also accepts explicit special-register names in `registers.tsv`. It rejects
partial records, short measurements, and failed decompression. A bounded scan
does not revalidate an unread compressed suffix; upstream validation receipts
provide the complete-file checksums.

At each delivery start, the analyzer evaluates a normal fetch block (first
taken, 64B window, or width) and a stable-branch trace. A trace must cross a
taken branch; it ends at an unstable conditional, indirect branch, return,
taken limit, or width. Accepted traces deliver in one ideal cycle; misses fall
back to **one** ordinary block. Baseline 2-taken packs at most two ordinary
blocks per cycle under the same width. Consequently, ideal TC need not beat
2-taken: stable stitching and two-block fetch address different restrictions.

## Submit the full fixed dataset

```bash
python3 scripts/submit_offline.py \
  --dataset /scratch/workloads/frontend_trace/spec_cpu2026/dataset_422 \
  --run results/round1_w16 --width 16 --max-taken 5 --concurrency 16
```

This freezes **422 unique runtime-matched points / 37 commands / 8 programs**,
their original weights and per-point measurement counts, analyzer sources,
binary hash, and configuration. Data under `/scratch/workloads/frontend_trace/spec_cpu2026/` is
read-only. Do not combine it with overlapping candidate directories. The
workloads were selected from literature; frontend-bound status is not yet
measured for every point.

The array requests `cpu-scavenger`, **1 CPU, 8GiB, 6 hours per point**, with
16 concurrent points by default. C++ replay and gzip decompression share the
allocated core. Slurm requeue uses isolated attempts; completed points are
preserved. A dependent summary job runs when the array terminates. Inspect:

```bash
cat results/round1_w16/jobs.json
squeue -j ARRAY_JOB_ID
python3 scripts/summarize.py results/round1_w16
```

After diagnosing failures or timeouts, submit unfinished points only:

```bash
python3 scripts/submit_offline.py --run results/round1_w16 --resume
```

For existing runs, `resource_policy.json` can override the historical CPU
request for subsequent submissions without changing the frozen experiment
configuration. Pending tasks in `round1_w16` were updated to one CPU; tasks
already running retain their allocations to preserve progress.

`--prepare-only` freezes a run without submitting it; `--benchmark NAME` and
`--limit N` select smaller scopes. Never run a full-point worker on the login
node merely because it uses few threads.

## Outputs and interpretation

Each point has a completion receipt, attempt logs, `summary_kv.csv`, supply,
length, gain, ending-reason, taken-crossing, and instruction-start cache-line
histograms, plus ranked capacity and approximate delta curves. The main metrics
are instructions/cycle, TC/2-taken ratio, and width utilization.

`scripts/summarize.py` emits per-point `all_summary.csv`,
`benchmark_summary.csv`, `status.json`, `report.md`, and three PNGs when
matplotlib is installed. Supply is retained original instruction mass divided
by weighted fetch cycles. Original omitted mass is reported, never silently
redistributed. Capacity curves rank hot traces by occurrence times benefit;
they model no LRU, set conflicts, or training latency. The line footprint counts
instruction starts, not instruction bytes crossing cache lines. TAGE-SC,
finite-cache timing, and 2-path are later rounds and are not claimed here.

## Top-1 / top-2 Jcache profiling

`build/path_profile` measures the benefit of storing two complete paths per PC,
each up to 16 instructions. It compares full-path coverage, correct-prefix
length, shared-prefix storage, and top-2 under the same 16 unique instruction
slots. Oracle ranks complete measured paths; online ranks only past windows
whose instructions have all been consumed, with a minimum of two occurrences.
The candidate dictionary is unbounded in this first study.

```bash
python3 scripts/submit_offline.py --experiment top2 \
  --run results/top2_w16 --width 16 --max-taken 5 --concurrency 16
python3 scripts/summarize.py results/top2_w16
```

All policies use the same ordinary fetch-block anchors, whose lookahead windows
overlap. **Correct instructions per anchor are not instructions per cycle.**
The two-path execution and bandwidth model follows this coverage study; two
stored paths do not imply twice the correct-path width. See
[the modeling and validation notes](top2_profiling.md) for the definitions.
