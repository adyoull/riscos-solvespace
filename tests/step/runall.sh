#!/bin/bash
# runall.sh DIR: convert every STEP file in DIR and run SolveSpace's check on it.
O=/opt/hm/src/mesa-20.3.5/build/src/mesa/drivers/osmesa
cd "$1"
for f in *.step *.STEP *.stp; do
  [ -f "$f" ] || continue
  n=${f%.*}
  t0=$(date +%s.%N)
  /home/claude/occ/conv/stepconv-host "$f" "$n.sstep" >/dev/null 2>/tmp/err || echo "CONVERT FAILED $(tail -1 /tmp/err)"
  t1=$(date +%s.%N)
  printf '%-34s %5.1fs %4s S %-22s %-9s | ' "${n:0:34}" "$(echo "$t1 - $t0" | bc)" "$(grep -c '^S ' "$n.sstep")" "$(grep '^X' "$n.sstep" | cut -c1-22)" "$(grep '^M' "$n.sstep")"
  SOLVESPACE_STEPCHECK="$PWD/$n.sstep" SOLVESPACE_DIR=/home/claude/ss/b-host LD_LIBRARY_PATH=$O timeout 600 /home/claude/ss/b-host/bin/solvespace 2>/dev/null | grep '^exact\|^cut:\|^mesh' | sed 's/exact: //;s/ surfaces, /S /;s/ curves//;s/boolean failed/fail/;s/naked edges/naked/' | tr '\n' '|'
  t2=$(date +%s.%N)
  printf ' %.1fs\n' "$(echo "$t2 - $t1" | bc)"
done
