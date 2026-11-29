# Repository Guidelines

## Project Structure & Module Organization

This project studies SPEC CPU2026 frontend supply: offline trace analysis first, then a decoupled ChampSim frontend, trace cache, and two-path execution. Read `三步走实施方案.md` before changing experimental assumptions. Organize C++ analysis code in `tools/`, Python utilities in `scripts/`, regression tests in `tests/`, and Slurm entry points in `slurm/`. Keep generated binaries in `build/` and experiment artifacts in `results/`.

## Build, Test, and Development Commands

The initial offline tooling uses C++17, Python 3.9+, gzip, and xz. Its development entry points are:

- `make build`: compile `build/tc_offline` with GCC.
- `make test`: run deterministic synthetic-trace regression tests.
- `make smoke`: exercise the analyzer on a short generated trace.
- `python3 scripts/submit_offline.py --help`: inspect manifest-based Slurm submission options.

Run these commands from the project root. Document new dependencies and commands in `README.md`; no formatter or linter is configured initially.

## Coding Style & Naming Conventions

Use four-space indentation in Python and two-space indentation in C++. Prefer `snake_case` for files, functions, configuration keys, and CSV columns. Keep counters and instruction addresses explicitly typed. Make experiment parameters CLI options; record their resolved values with every run. Label ideal supply estimates separately from measured timing-model IPC.

## Testing Guidelines

Use Python `unittest` in `tests/test_*.py`. Verify hand-calculable branch patterns, fetch boundaries, warmup exclusion, truncated input rejection, compressed readers, and register mappings. Before full submission, validate a bounded real-trace sample. There is no coverage threshold yet; verify correctness invariants and expected numerical results.

## Data & Compute Rules

Treat `/scratch/workloads/spec26/` as read-only. Start with `dataset_422/manifest.json`; preserve point IDs, original weights, and per-point `simulation_parameters.json`. Read each trace's `registers.tsv`; register IDs vary by recording. Report retained and omitted mass, and aggregate supply through weighted cycles rather than averaging ratios.

Local work must stay within **4 CPU cores and 16GB aggregate memory**. Submit full-dataset analysis and larger jobs through Slurm using `--partition=cpu-scavenger`. Save job IDs, logs, input provenance, parameters, and completion status. Preserve successful results across retries.

## Commit & Pull Request Guidelines

This workspace has no Git history yet. Use imperative, scoped subjects such as `offline: validate trace register mappings`. Describe the hypothesis, implementation, exact validation commands, dataset scope, and relevant result tables. Link issues when available; include plots when conclusions depend on them. Exclude traces, binaries, and bulk generated results from commits.
