#!/usr/bin/env bash
#SBATCH --partition=cpu-scavenger
#SBATCH --job-name=micro27-offline
#SBATCH --cpus-per-task=1
#SBATCH --mem=8G
#SBATCH --time=06:00:00
#SBATCH --requeue

set -euo pipefail
export OMP_NUM_THREADS=1
export OPENBLAS_NUM_THREADS=1
export MKL_NUM_THREADS=1
export NUMEXPR_NUM_THREADS=1
export PYTHONUNBUFFERED=1

exec "$2" "$1/code/scripts/run_offline_point.py" --run "$1" --index "${SLURM_ARRAY_TASK_ID}"
