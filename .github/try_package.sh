#!/bin/bash
# SPDX-License-Identifier: MIT
# Installs the finished package the way a user would, checks the installed plugins with independent tools, and removes
# them again. It changes the computer it runs on, so it refuses to run anywhere but in CI.
set -Eeuo pipefail
trap 'echo "try_package.sh: stopped at line $LINENO: $BASH_COMMAND" >&2' ERR
[ "${CI:-}" = true ] || { echo "try_package.sh is only for CI" >&2; exit 1; }
export BELETH_NETWORK_LOCAL=1  # Validators try every setting. Beleth Network must not send to anyone.
packages="${1:?usage: try_package.sh <folder with the package>}"
expected=$(grep -c '^beleth_add_plugin(' plugins/CMakeLists.txt)
tools=$(mktemp -d)

fetch() {  # <address> <folder>
  mkdir -p "$tools/$2"
  curl -sSfL --retry 3 -o "$tools/$2.zip" "$1"
  # CMake unpacks everything, and is there on every system. Windows has no unzip.
  (cd "$tools/$2" && cmake -E tar xf "../$2.zip" && for archive in *.tar.gz; do
    [ ! -f "$archive" ] || cmake -E tar xf "$archive"
  done)
}

case "$RUNNER_OS" in
  macOS)
    clap_folder="$HOME/Library/Audio/Plug-Ins/CLAP" vst3_folder="$HOME/Library/Audio/Plug-Ins/VST3"
    clap_build=macos-universal pluginval_build=macOS pluginval=pluginval.app/Contents/MacOS/pluginval
    install_it() { installer -pkg "$packages"/*.pkg -target CurrentUserHomeDirectory; }
    remove_it() { rm -rf "$HOME/Library/Audio/Plug-Ins"/*/"Beleth "*; } ;;
  Windows)
    clap_folder="/c/Program Files/Common Files/CLAP" vst3_folder="/c/Program Files/Common Files/VST3"
    clap_build=windows pluginval_build=Windows pluginval=pluginval.exe
    install_it() { MSYS2_ARG_CONV_EXCL='*' "$packages"/*.exe /VERYSILENT /SUPPRESSMSGBOXES /NORESTART; }
    remove_it() {
      MSYS2_ARG_CONV_EXCL='*' "/c/Program Files/Beleth Simple Plugins/unins000.exe" /VERYSILENT /SUPPRESSMSGBOXES
      # The uninstaller goes on in a copy of itself.
      for _ in $(seq 30); do [ -d "/c/Program Files/Beleth Simple Plugins" ] || break; sleep 1; done
    } ;;
  Linux)
    clap_folder="$HOME/.clap" vst3_folder="$HOME/.vst3"
    clap_build=ubuntu-22.04 pluginval_build=Linux pluginval=pluginval
    tar -xzf "$packages"/*.tar.gz -C "$tools"
    install_it() { "$tools"/Beleth-*/install.sh; }
    remove_it() { "$tools"/Beleth-*/install.sh --remove; } ;;
esac

must_have() {  # <count>
  local folder found
  for folder in "$clap_folder" "$vst3_folder"; do
    # A new computer does not have these folders yet, which counts as no plugins.
    found=$({ find "$folder" -mindepth 1 -maxdepth 1 -name 'Beleth *' 2> /dev/null || true; } | wc -l)
    [ "$found" -eq "$1" ] || { echo "$found instead of $1 plugins in $folder" >&2; exit 1; }
  done
}

must_have 0
install_it
must_have "$expected"
echo "Installed $expected plugins in each format."

fetch "https://github.com/free-audio/clap-validator/releases/download/0.4.1/clap-validator-0.4.1-127-g152b982-$clap_build.zip" clap
fetch "https://github.com/Tracktion/pluginval/releases/download/v1.0.4/pluginval_$pluginval_build.zip" vst3
CLAP_VALIDATOR=$(find "$tools/clap" -type f \( -name clap-validator -o -name clap-validator.exe \) | head -1)
PLUGINVAL="$tools/vst3/$pluginval" LOGS="$tools/logs"
chmod +x "$CLAP_VALIDATOR" "$PLUGINVAL"
mkdir "$LOGS"
export CLAP_VALIDATOR PLUGINVAL LOGS

check() {
  local name log
  name=$(basename "$1")
  [ "$RUNNER_OS" != Windows ] || set -- "$(cygpath -w "$1")"
  log="$LOGS/$name.txt"
  case "$name" in
    # Version 0.4.1 deadlocks on every plugin with two presets. Fixed upstream after the release: drop the exclusion with
    # the next one. host_can_browse_and_load_presets covers the same ground.
    *.clap) set -- "$CLAP_VALIDATOR" validate --only-failed --exclude 'preset-discovery-(crawl|load)' "$1" ;;
    *.vst3) set -- "$PLUGINVAL" --strictness-level 10 --timeout-ms 120000 --validate "$1" ;;
  esac
  if "$@" > "$log" 2>&1; then echo "ok      $name"; else echo "FAILED  $name"; tail -40 "$log"; return 1; fi
}
export -f check
failed=no  # After a failure, go on: one run shows everything there is to see.
find "$clap_folder" "$vst3_folder" -mindepth 1 -maxdepth 1 -name 'Beleth *' -print0 |
  xargs -0 -n 1 -P 4 bash -c 'check "$0"' || failed=yes

if [ "$RUNNER_OS" = macOS ]; then
  killall -9 AudioComponentRegistrar 2> /dev/null || true  # Finds new Audio Units at once.
  for _ in $(seq 30); do
    auval -a 2> /dev/null | grep ' Blth ' > "$tools/units" || true
    found=$(wc -l < "$tools/units")
    [ "$found" -lt "$expected" ] || break
    sleep 2
  done
  [ "$found" -eq "$expected" ] || { echo "macOS lists $found instead of $expected Audio Units" >&2; exit 1; }
  while read -r type code maker _; do
    auval -v "$type" "$code" "$maker" > "$LOGS/$code.txt" 2>&1 < /dev/null ||
      { echo "FAILED  $type $code"; tail -40 "$LOGS/$code.txt"; failed=yes; }
  done < "$tools/units"
  echo "Apple's validation ran for $((found)) Audio Units."
fi

remove_it
must_have 0
echo "Removed."
[ $failed = no ] || { echo "Some checks failed: look for FAILED above." >&2; exit 1; }
echo "Every check passed."
