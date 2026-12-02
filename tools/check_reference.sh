#!/usr/bin/env bash
# Generate a scenario, run it through fundledger and through the independent
# Python reference model, and require identical NAVs and order results.
# usage: tools/check_reference.sh BUILD_DIR [seed] [orders_per_day]
set -euo pipefail
BUILD=${1:?build dir}
SEED=${2:-1}
OPD=${3:-40}
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

python3 "$HERE/gen_scenario.py" --out "$WORK/sc" --seed "$SEED" --orders-per-day "$OPD" >/dev/null
"$BUILD/fundledger" init --db "$WORK/f.db" --scenario "$WORK/sc" >/dev/null
"$BUILD/fundledger" run --db "$WORK/f.db" --scenario "$WORK/sc" >/dev/null
"$BUILD/fundledger" export --db "$WORK/f.db" --out "$WORK/engine" >/dev/null
python3 "$HERE/reference_model.py" --scenario "$WORK/sc" --out "$WORK/ref" >/dev/null
"$BUILD/fundledger" recon --db "$WORK/f.db" >"$WORK/recon.txt" || { cat "$WORK/recon.txt"; exit 1; }

navs=$(($(wc -l <"$WORK/ref/navs.csv") - 1))
orders=$(($(wc -l <"$WORK/ref/orders.csv") - 1))
days=$(cut -d, -f1 "$WORK/ref/navs.csv" | tail -n +2 | sort -u | wc -l)
priced=$(grep -c ',SETTLED,\|,PRICED,' "$WORK/ref/orders.csv" || true)
rejected=$(grep -c ',REJECTED,' "$WORK/ref/orders.csv" || true)
if diff -q "$WORK/engine/navs.csv" "$WORK/ref/navs.csv" >/dev/null && diff -q "$WORK/engine/orders.csv" "$WORK/ref/orders.csv" >/dev/null; then
  echo "seed $SEED: MATCH  $days valuation days, $navs class NAVs, $orders orders ($priced priced, $rejected rejected); recon clean"
else
  echo "seed $SEED: MISMATCH"
  diff "$WORK/engine/navs.csv" "$WORK/ref/navs.csv" | head -5 || true
  diff "$WORK/engine/orders.csv" "$WORK/ref/orders.csv" | head -5 || true
  exit 1
fi
if [[ -n "${KEEP:-}" ]]; then mkdir -p "$KEEP"; cp -r "$WORK"/{sc,engine,ref,recon.txt} "$KEEP"/; fi
