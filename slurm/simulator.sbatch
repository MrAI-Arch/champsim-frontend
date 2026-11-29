#!/usr/bin/env bash
#SBATCH --partition=cpu-scavenger
#SBATCH --job-name=micro27-simulator
#SBATCH --cpus-per-task=1
#SBATCH --mem=8G
#SBATCH --time=02:00:00
#SBATCH --requeue

set -euo pipefail
export OMP_NUM_THREADS=1
export OPENBLAS_NUM_THREADS=1
export MKL_NUM_THREADS=1

# Arguments: repository-root followed by ordinary simulator CLI arguments.
task_root="$1"
shift
exec "$task_root/simulator/bin/frontend_w16" "$@"
