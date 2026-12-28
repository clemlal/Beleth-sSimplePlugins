#!/bin/bash
# SPDX-License-Identifier: MIT
# package.sh <build folder> [<output folder>]: makes what people download, for the system it runs on.
#
#   macOS    an installer (.pkg)
#   Windows  an installer (.exe, needs Inno Setup 6) and a .zip
#   Linux    a .tar.gz with an install script
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
build="${1:?usage: package.sh <build folder> [<output folder>]}"
output="${2:-$here/../dist}"
mkdir -p "$output"
output="$(cd "$output" && pwd)"
version=$(sed -nE 's/^project\(.* VERSION ([0-9.]+).*/\1/p' "$here/../CMakeLists.txt")
expected=$(grep -c '^beleth_add_plugin(' "$here/../plugins/CMakeLists.txt")

case "$(uname -s)" in
  Darwin) exec "$here/macos.sh" "$build" "$output" ;;
  Linux) system="Linux-$(uname -m)" ;;
  MINGW* | MSYS*) system=Windows-x64 ;;
  *) echo "package.sh: unknown system $(uname -s)" >&2; exit 1 ;;
esac

name="Beleth-Simple-Plugins-$version-$system"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/$name"/{CLAP,VST3}
for format in clap vst3; do
  folder="$work/$name/$(echo $format | tr '[:lower:]' '[:upper:]')"
  find "$build/plugins" -name "Beleth *.$format" -prune -exec cp -R {} "$folder" \;
  count=$(find "$folder" -mindepth 1 -maxdepth 1 | wc -l)
  [ "$count" -eq "$expected" ] || { echo "package.sh: $count of $expected .$format plugins in $build" >&2; exit 1; }
done
"$here/licences.sh" "$build" > "$work/$name/LICENCES.txt"

if [ "$system" = Windows-x64 ]; then
  cmake -E chdir "$work" cmake -E tar cf "$(cygpath -m "$output")/$name.zip" --format=zip "$name"
  # Without this, the shell takes options such as /O for paths.
  MSYS2_ARG_CONV_EXCL='*' "${ISCC:-/c/Program Files (x86)/Inno Setup 6/ISCC.exe}" /Qp "/DVersion=$version" \
    "/DStage=$(cygpath -w "$work/$name")" "/O$(cygpath -w "$output")" "/F$name" "$(cygpath -w "$here/windows.iss")"
  echo "$output/$name.exe"
else
  cp "$here/install-linux.sh" "$work/$name/install.sh"
  chmod 755 "$work/$name/install.sh"
  tar -C "$work" --owner=0 --group=0 -czf "$output/$name.tar.gz" "$name"
  echo "$output/$name.tar.gz"
fi
