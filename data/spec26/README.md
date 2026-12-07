# Existing SPEC CPU2026 trace catalog

Canonical dataset: `/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/` (read-only).
Original SPEC runtime tree: `/scratch/workloads/frontend_trace/spec_cpu2026/spec/`.
The delivered dataset also contains `spec/benchspec/CPU/`, `assets/`,
`profiles/`, and `provenance/`; the original manifest maps the ELF image paths.

## Inventory

| Benchmark | Points |
|---|---:|
| 709.cactus_r | 16 |
| 710.omnetpp_r | 72 |
| 714.cpython_r | 43 |
| 723.llvm_r | 22 |
| 727.cppcheck_r | 44 |
| 735.gem5_r | 43 |
| 748.flightdm_r | 109 |
| 753.ns3_r | 73 |
| Total / 37 commands | 422 |

`manifest.json`, `trace_paths.tsv`, `README.txt`, and `VERIFIED.json` are exact
copies of the delivered dataset metadata. `points.tsv` adds absolute and
dataset-relative trace/disassembly paths, sizes, original weights, warmup/ROI,
register-map paths and metadata hashes. `points/<command>/<cluster>/` stores
small copies of each `registers.tsv` and `simulation_parameters.json`.
`command_mass.tsv` reports retained/omitted mass separately for every command.

## Resolve an input

```bash
export SPEC26_DATASET=/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422
python3 scripts/check_dataset.py --point 723.llvm_r.cmd01/cluster03.i000263
```

For example, its ChampSim trace is:

```text
/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/points/723.llvm_r.cmd01/cluster03.i000263/cluster03.i000263.champsimtrace.gz
```

The same directory contains `cluster03.i000263.pt.gz`,
`cluster03.i000263.disasm.tsv`, `registers.tsv`, and
`simulation_parameters.json`. Use the parameters file, rather than the larger
`region.measurement` in the manifest: most simulations reserve the final 100K
records for lookahead and therefore measure 99.9M instructions. Do not loop the
finite trace (`--no-repeat`). Read each point's own register mapping.

## Data access and verification

The Git repository contains metadata and paths. About 414.6 GB compressed
ChampSim traces, 320.5 GB PT traces, 1.68 GB disassembly, and SPEC source/input/
ELF assets remain in the shared dataset. A clone on this cluster uses these
paths immediately; another machine needs a separate copy or mount, after which
`SPEC26_DATASET` remaps the relative paths. Do not dereference old absolute
candidate paths when the delivered `binary_trace`/`region_disassembly` exists.

`check_dataset.py` checks the frozen manifest SHA256, all file sizes/existence,
and hashes of small parameter/register files. Trace SHA256 values come from
the existing full-audit receipts, not a new 735 GB scan. Regenerate the catalog
with `scripts/export_dataset_catalog.py --dataset ... --output ...`.

Scope files under `experiments/scopes/` select existing points without changing
their weights. They do not imply that every delivered point is frontend bound.
Aggregate supply through weighted cycles and report omitted mass explicitly.

The original copied `trace_paths.tsv` records capture-time paths. Use the absolute
paths in `points.tsv` or `/scratch/workloads/frontend_trace/catalog/trace_paths.tsv`
for current data access.
