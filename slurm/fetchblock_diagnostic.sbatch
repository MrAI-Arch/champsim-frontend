#!/usr/bin/env bash
# Arguments: root binary trace code output policy fetch_blocks
#SBATCH --partition=eda
#SBATCH --cpus-per-task=1
#SBATCH --mem=8G
#SBATCH --time=02:00:00

set -euo pipefail
root="$1"
binary="$2"
trace="$3"
code="$4"
output="$5"
policy="$6"
fetch_blocks="$7"
exec python3 "$root/scripts/run_fetchblock_diagnostic.py" \
  --root "$root" --binary "$binary" --trace "$trace" --code-map "$code" \
  --output "$output" --policy "$policy" --fetch-blocks "$fetch_blocks"
