#!/usr/bin/env bash
# One frozen SimPoint, one CPU. Arguments: root output policy binary scope profile ideal_backend fetch_blocks.
#SBATCH --partition=cpu-scavenger
#SBATCH --job-name=micro27-2path
#SBATCH --cpus-per-task=1
#SBATCH --mem=8G
#SBATCH --time=08:00:00
#SBATCH --requeue

set -euo pipefail
root="$1"
output="$2"
policy="$3"
binary="$4"
scope="$5"
frontend_profile="${6:-baseline}"
ideal_backend="${7:-0}"
fetch_blocks="${8:-2}"
extra=()
if [[ "$ideal_backend" == "1" ]]; then extra+=(--ideal-backend); fi
exec python3 "$root/scripts/run_simulator_2path_upper.py" \
  --manifest "${SPEC26_DATASET:-/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422}/manifest.json" \
  --scope "$scope" --binary "$binary" --output "$output" \
  --policy "$policy" --index "$SLURM_ARRAY_TASK_ID" --frontend-profile "$frontend_profile" \
  --fetch-blocks "$fetch_blocks" "${extra[@]}"
