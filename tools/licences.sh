#!/bin/bash
# SPDX-License-Identifier: MIT
# licences.sh <build folder>: prints every credit and licence text that has to travel with the finished plugins.
set -euo pipefail
source_dir="$(cd "$(dirname "$0")/.." && pwd)"
build="${1:?usage: licences.sh <build folder>}"

section() { printf '\n\n%s\n%s\n\n' "$1" "$(printf '%*s' "${#1}" '' | tr ' ' '=')"; }
# The first file of this name in a library that the build downloaded.
from_build() {
  local file
  file=$(find "$build" -path "*/$1" -not -path '*/CMakeFiles/*' -print | head -1)
  [ -n "$file" ] || { echo "licences.sh: no $1 in $build" >&2; exit 1; }
  cat "$file"
}

printf "Beleth's Simple Plugins are free: use them for anything, share them, change them.\n"
printf 'Below are the credits and licences of everything inside.\n'
section "Beleth's Simple Plugins"; cat "$source_dir/LICENSE"
section "What else is inside"; sed 1,2d "$source_dir/THIRD_PARTY.md"
section "Impulse responses in Beleth Convolver"; sed -e 1,2d -e '/^## Adding one/,$d' "$source_dir/resources/ir/README.md"
section "Sounds in Beleth Sampler"; sed -e 1,2d -e '/^## Adding one/,$d' "$source_dir/resources/samples/README.md"
section "CLAP"; from_build cpm/clap/LICENSE
section "clap-wrapper"; from_build clap-wrapper-src/LICENSE
section "VST 3 SDK"; from_build cpm/vst3sdk/LICENSE.txt
if [ "$(uname)" = Darwin ]; then section "AudioUnitSDK"; from_build cpm/AudioUnitSDK/LICENSE.txt; fi
section "Inter"; cat "$source_dir/third_party/inter/LICENSE.txt"
