#!/bin/bash
# Run N64Recomp on the Remix ROM, harvest "Unhandled branch" / "No function for jal target" targets as new function starts,
# regenerate symbols.toml and repeat until the set stops growing.   usage: iterate.sh WORKDIR VANILLA_TOML ROM SYM
set -e
W=$1; V=$2; ROM=$3; SYM=$4; H=$(cd "$(dirname "$0")" && pwd)
cd "$W"; touch extra.txt nosplit.txt
for i in $(seq 1 25); do
  cp "$V" symbols.toml
  python3 "$H/remix_section.py" --rom "$ROM" --sym "$SYM" --toml symbols.toml --extra extra.txt --nosplit nosplit.txt
  rm -rf RecompiledFuncs; mkdir RecompiledFuncs
  { awk 'NF==2' nosplit.txt; cat midforce.txt 2>/dev/null; } > mid.txt   # no-split / jump-table targets become mid-function entry points
  N64R_MIDFILE=$W/mid.txt N64R_KEEP_GOING=1 N64Recomp us.toml >o.txt 2>e.txt || true
  n0=$(cat extra.txt nosplit.txt | sort -u | wc -l)
  python3 "$H/harvest.py" "$W"
  n1=$(cat extra.txt nosplit.txt | sort -u | wc -l)
  echo "pass $i: $n0 -> $n1, errors $(grep -c 'Error recompiling' e.txt)"
  [ "$n1" = "$n0" ] && break
done
