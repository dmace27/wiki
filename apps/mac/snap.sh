#!/usr/bin/env bash
# Draw a demo screen to a PNG: ./snap.sh out.png [launch options]
# Example: ./snap.sh /tmp/pages.png --screen note:nt_prob8 --appearance dark --size 1180x760
set -euo pipefail
cd "$(dirname "$0")"
out=$1; shift
demo=(--demo)
for option in "$@"; do [[ $option == --demo || $option == --project ]] && demo=(); done
# The limit stops a hung launch from leaving an app behind.
perl -e 'alarm 40; exec @ARGV' .build/debug/KnowledgeCompiler ${demo[@]+"${demo[@]}"} "$@" --snapshot "$out"
echo "$out"
