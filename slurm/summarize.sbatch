#!/usr/bin/env bash
#SBATCH --partition=cpu-scavenger
#SBATCH --job-name=micro27-summary
#SBATCH --cpus-per-task=1
#SBATCH --mem=2G
#SBATCH --time=00:20:00
#SBATCH --requeue

set -euo pipefail
export OMP_NUM_THREADS=1
export OPENBLAS_NUM_THREADS=1
export PYTHONUNBUFFERED=1
exec "$2" "$1/code/scripts/summarize.py" "$1"
