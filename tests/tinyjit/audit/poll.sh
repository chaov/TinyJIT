#!/usr/bin/env bash
# Inspect the otherwise unobservable argument to a leaf that ignores it.
# Run from the repository root with the Debug qjs as the first argument.
set -euo pipefail
dir=$(dirname "$0")
script=$(mktemp)
trap 'rm -f "$script"' EXIT
line=$(awk '/rt->jit_stats.interrupts\+\+;/{print NR}' src/tinyjit/runtime/runtime.inc)
[[ "$line" =~ ^[0-9]+$ ]]
cat >"$script" <<EOF
set pagination off
break src/tinyjit/runtime/runtime.inc:$line if code->dependency_count == 2
commands
silent
printf "poll pc=%d depth=%d arg=%.17g\\n", exit->pc, exit->depth, stack[1].u.float64
if exit->depth != 2 || stack[1].tag != JS_TAG_FLOAT64 || stack[1].u.float64 != 7.75
  quit 1
end
continue
end
run
EOF
gdb -q -batch -nx -iex 'set auto-load off' -iex 'set debuginfod enabled off' \
    -x "$script" --args "$1" --jit=on --jit-threshold=2 --jit-stats \
    -e "$(cat "$dir/poll.js")" 2>&1 | awk '{print} /^poll / {n++} END {exit !n}'
