#!/bin/bash
# SPDX-License-Identifier: MIT
# compiler_messages.sh <build log>: lists every error of a Visual Studio build and every warning about our own code, once
# each. Fails if there are any.
set -euo pipefail
log="${1:?usage: compiler_messages.sh <build log>}"
# The other projects belong to clap-wrapper and the VST3 SDK.
ours='[\\/]beleth[-_][a-z_]+\.vcxproj\]' theirs='_(clap|vst3)\.vcxproj\]'
found=$({
  grep -E ': (fatal )?error ' "$log" || true
  grep -E ': warning C[0-9]+: ' "$log" | grep -E "$ours" | grep -vE "$theirs" || true
} | sed -E 's/^ *([0-9]+>)? *//' | sort -u)
[ -n "$found" ] || { echo "No errors, and no warnings about our own code."; exit 0; }
echo "$found"
exit 1
