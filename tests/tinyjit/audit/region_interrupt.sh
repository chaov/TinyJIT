#!/usr/bin/env bash
# Run from repository root. Arguments are upstream build, JIT build, output,
# optional source, and optional extra compiler flags.
set -euo pipefail
stock=$1
build=$2
out=$3
mkdir -p "$out"
source_file=${4:-tests/tinyjit/audit/region_interrupt.c}
extra=("${@:5}")
cc -O2 -Iinclude -DSTOCK "${extra[@]}" "$source_file" "$stock/libqjs.a" -lm -ldl -o "$out/reference"
flags=()
if [[ -f "$build/CMakeFiles/qjs_exe.dir/link.txt" ]]; then
    mapfile -t flags < <(grep -oE -- '-fsanitize=[^ ]+' "$build/CMakeFiles/qjs_exe.dir/link.txt" || true)
fi
cc -O2 -Iinclude "${flags[@]}" "${extra[@]}" "$source_file" "$build/libqjs.a" -lm -ldl -o "$out/test"
"$out/reference" > "$out/stock.log"
for mode in off on; do
    "$out/test" "$mode" > "$out/$mode.log"
    diff -u "$out/stock.log" "$out/$mode.log"
done
