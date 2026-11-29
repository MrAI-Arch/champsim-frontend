#!/usr/bin/env bash
#SBATCH --partition=cpu-scavenger
#SBATCH --job-name=spec26-native-screen
#SBATCH --cpus-per-task=1
#SBATCH --mem=8G
#SBATCH --time=1-00:00:00
#SBATCH --requeue

set -euo pipefail
export OMP_NUM_THREADS=1
export OPENBLAS_NUM_THREADS=1
export MKL_NUM_THREADS=1
export PYTHONUNBUFFERED=1

exec python3 "$1/scripts/spec26_native_worker.py" \
  --manifest "$2" --output "$3" --work "$4" \
  "${@:5}"
