#!/usr/bin/env bash
# Intake benchmark matrix, 3 repetitions each. usage: bench/run_intake.sh BUILD_DIR [orders] [dir]
set -euo pipefail
BUILD=${1:?build dir}
N=${2:-4000}
DIR=${3:-/tmp}
for sync in full normal; do
  for mode in direct group; do
    for t in 1 2 4 8; do
      for rep in 1 2 3; do
        "$BUILD/intake_bench" --threads "$t" --orders $((N / t)) --mode "$mode" --sync "$sync" --dir "$DIR"
      done
    done
  done
done
