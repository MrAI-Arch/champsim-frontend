# Frontend research handoff

The checked-in implementation includes the decoupled frontend, retirement-trained Jcache, and ideal 2-path Jcache upper bound.

This is a source snapshot of `/scratch/ningzhiai/micro27_frontend`, exported for
an independent frontend project. Read `technical_route.md` for the complete model
and `implementation_history.md` for the development sequence before changing anssumption. The original simulator checkout and completed experiment directories
are retained on the cluster. Source checksums and validation receipts are under
`experiments/`.

## Entry points

| Task | Files |
|---|---|
| Change prediction, BTB, RAS, cache training | `simulator/src/frontend.cc`, `simulator/inc/frontend.h` |
| Change stage timing, supply, ordering, recovery | `simulator/src/ooo_cpu.cc`, `simulator/inc/ooo_cpu.h` |
| Change knobs and oracle wiring | `simulator/src/main.cc`, `simulator/branch/perfect/` |
| Change emitted measurements | `simulator/src/json_printer.cc`, frontend counters |
| Change standard core/cache parameters | `simulator/champsim_config.json` |
| Reproduce latest relaxed diagnostic | `simulator/config/frontend/w16_pure_fe.json` |
| Convert delivered static metadata | `scripts/prepare_simulator_code.py` |
| Run a frozen point/policy | `scripts/run_simulator_2path_upper.py` |
| Submit independent 1-core arrays | `scripts/submit_simulator_2path_upper.py`, `slurm/simulator_2path_upper.sbatch` |

Read `simulator/FRONTEND.md` and `docs/technical_route.md` before changing assumptions. The checked-in model
is trace-guided with target-error stalls. It is useful as a starting point, but
a physical direction predictor, wrong-path execution or realistic simultaneous
two-path execution needs explicit additional modeling.

## Reuse without mixing experiments

Create a branch from tag `frontend-snapshot-v1`; use a new output directory for
each configuration. Record the JSON profile plus the complete runtime command.
`frontend_profile` in the Python runner is an experiment label, not a mechanism
that changes the compiled backend. Use the matching compiled JSON configuration.

The exported submitter now forwards `--fetch-blocks` to the worker, which was
previously missing. The worker accepts `SPEC26_DATASET` for relocated data.
These are packaging fixes; timing-model C++ sources are preserved verbatim.
The pinned vcpkg gitlink is moved to `simulator/vcpkg` at the repository root.

Full-point simulations run through Slurm on `cpu-scavenger`, 1 CPU and 8 GiB
per task, with no array concurrency cap. For a frequently preempted diagnostic,
the user also permits the EDA partition with at most 8 concurrent tasks.
Small local validation stays within 4 cores and 16 GiB aggregate memory.

## Reference results

The nine completed runs in `experiments/reference_w16/` used the same original
binary SHA256 `cf0818be31b1788debc7e9cba3f3192a577c9395b39e18b1bce30208adeb02fa`,
100M warmup, 99.9M ROI, 16 blocks/cycle and `--ideal-backend`.

| Point | Baseline IPC | Top-1 | Ideal top-2 |
|---|---:|---:|---:|
| llvm cmd00 / cluster08.i005909 | 14.3295 | 15.5208 | 15.5656 |
| llvm cmd01 / cluster03.i000263 | 7.0314 | 9.0843 | 9.2359 |
| cppcheck cmd02 / cluster05.i004528 | 15.0535 | 15.7825 | 15.7824 |

These are individual diagnostic points, not weighted benchmark averages.
`RESULT.json`, `invocation.json`, `provenance.json`, and `COMPLETE.json` preserve
the original measurements and paths. `summary.csv` is derived from them.
The `main_60.json` scope preserves the previous main experiment selection;
its 120 top-1/top-2 tasks used an older binary, so do not merge them with this
reference table without explicitly distinguishing versions.

Before interpreting a bottleneck, distinguish IFETCH admission, completed
I-cache delivery, rename throughput and retirement. Current cycle classifiers
are heuristics and can label a handoff wait as I-cache wait. Target misses remain
possible with perfect conditional direction, and a full FTQ is not sufficient
evidence of frontend starvation.
