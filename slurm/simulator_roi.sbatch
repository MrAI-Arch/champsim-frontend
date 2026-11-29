#!/usr/bin/env bash
#SBATCH --partition=cpu-scavenger
#SBATCH --job-name=micro27-dir-tc
#SBATCH --cpus-per-task=1
#SBATCH --mem=8G
#SBATCH --time=08:00:00
#SBATCH --requeue

set -euo pipefail
export OMP_NUM_THREADS=1
export OPENBLAS_NUM_THREADS=1
export MKL_NUM_THREADS=1
export NUMEXPR_NUM_THREADS=1
export PYTHONUNBUFFERED=1

root="$1"
output="$2"
policy="${3:-both}"
if [[ "$policy" == "both" ]]; then
  policy_output="$output"
else
  policy_output="$output/$policy"
fi
scope="$policy_output/scope.json"
exec python3 "$root/scripts/run_simulator_roi.py" --index "${SLURM_ARRAY_TASK_ID}" \
  --scope "$scope" --binary "$root/simulator/bin/frontend_w16" --output "$policy_output" --policy "$policy"
