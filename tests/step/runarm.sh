#!/bin/bash
# runarm.sh DIR OUTDIR: the ARM Linux converter under qemu with RISC OS's
# alignment rules, on every STEP file in DIR; then SolveSpace's check.
. /home/claude/ss/env.sh
O=/opt/hm/src/mesa-20.3.5/build/src/mesa/drivers/osmesa
mkdir -p "$2"
cd "$1"
for f in *.step *.STEP *.stp; do
  [ -f "$f" ] || continue
  n=${f%.*}
  t0=$(date +%s.%N)
  QEMU=$RISCOS_TOOLCHAIN/bin/qemu-arm-aligntrap timeout 900 /opt/ref/riscos-crossdev/qemu/aligntrap.sh /home/claude/occ/out/stepconv-arm "$f" "$2/$n.sstep" >/dev/null 2>/tmp/err-arm
  rc=$?
  t1=$(date +%s.%N)
  printf '%-34s rc %3d %6.1fs %4s S %-8s %-9s | ' "${n:0:34}" $rc "$(echo "$t1 - $t0" | bc)" "$(grep -c '^S ' "$2/$n.sstep" 2>/dev/null)" "$(grep '^X' "$2/$n.sstep" 2>/dev/null | cut -c1-8)" "$(grep '^M' "$2/$n.sstep" 2>/dev/null)"
  SOLVESPACE_STEPCHECK="$2/$n.sstep" SOLVESPACE_DIR=/home/claude/ss/b-host LD_LIBRARY_PATH=$O timeout 600 /home/claude/ss/b-host/bin/solvespace 2>/dev/null | grep '^exact\|^cut:\|^mesh' | sed 's/exact: //;s/; [0-9]* surfaces.*naked edges/ naked/;s/cut: boolean failed/cut fail/;s/[0-9]* surfaces, [0-9]* triangles, //' | tr '\n' '|'
  echo
done
