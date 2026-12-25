#!/usr/bin/env bash
# Build and run the Swift tests. Extra arguments go to `swift test`, such as
# `--filter PageTextTests`.
set -euo pipefail
cd "$(dirname "$0")"
source ./env.sh
# With only the Command Line Tools installed, SwiftPM doesn't always find the
# plug-in behind @Test and #expect.
plugins=/Library/Developer/CommandLineTools/usr/lib/swift/host/plugins/testing
options=()
[[ ! -d $plugins ]] || options=(-Xswiftc -plugin-path -Xswiftc "$plugins")
swift test "${options[@]}" "$@"
