#!/usr/bin/env bash
# Measure what the app costs while it sits open: ./measure.sh [launch options]
# Uses dist/ if built, or the debug binary. CPU is processor time actually used
# over ten idle seconds, so short bursts can't hide between samples.
set -euo pipefail
cd "$(dirname "$0")"
binary="dist/Knowledge Compiler.app/Contents/MacOS/KnowledgeCompiler"
[[ -x $binary && -z ${DEBUG_BINARY:-} ]] || binary=.build/debug/KnowledgeCompiler
"$binary" "${@:---demo}" & pid=$!
trap 'kill $pid 2>/dev/null || true' EXIT
# ps prints minutes:seconds.hundredths of processor time.
cpu() { ps -o time= -p $pid | awk -F: '{ s = 0; for (i = 1; i <= NF; i++) s = s * 60 + $i; print s }'; }
sleep 6
before=$(cpu); sleep 10; after=$(cpu)
awk -v a="$before" -v b="$after" -v l="$before" 'BEGIN { printf "launch: %.2f s of CPU\nidle: %.2f%% CPU over 10 s\n", l, (b - a) * 10 }'
footprint -p $pid 2>/dev/null | grep -m1 -i 'footprint:' || ps -o rss= -p $pid
