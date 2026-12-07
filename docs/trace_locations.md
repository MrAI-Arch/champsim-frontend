# Current shared trace locations

The shared collection was physically reorganized on 2026-12-07. Its root is
`/scratch/workloads/frontend_trace/`. The former `/scratch/workloads/spec26`
and `/scratch/workloads/BTB` entries no longer exist; no compatibility links
were created.

Use these paths for new runs:

| Resource | Current path |
|---|---|
| Fixed 422-point SPEC2026 dataset | `/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422` |
| PostgreSQL/BenchBase data | `/scratch/workloads/frontend_trace/postgresql_benchbase` |
| Earlier BTB experiments | `/scratch/workloads/frontend_trace/btb_experiments` |
| Unified 574-point trace catalog | `/scratch/workloads/frontend_trace/catalog/trace_paths.tsv` |

The original manifests, validation receipts and completed experiment commands
retain historical absolute paths so their hashes and provenance remain useful.
For current absolute paths, use the unified catalog or each dataset's
`trace_paths.current.tsv`. The SPEC runners resolve relative manifest fields
under the new dataset root. `SPEC26_DATASET` can override the exported Slurm
worker's dataset path.

All regular files are readable and directories traversable by other users.
Keep new code and outputs in personal workspaces. The top-level data README
and `catalog/path_mapping.json` document the complete relocation mapping.

`AGENTS.md` preserves its original content; its old dataset-root reference
refers to the current SPEC2026 path above.
