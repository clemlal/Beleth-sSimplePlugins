#!/bin/sh
# SPDX-License-Identifier: MIT
# Installs Beleth's Simple Plugins for the current user, or takes them away again:
#
#   ./install.sh
#   ./install.sh --remove
set -eu
here=$(cd "$(dirname "$0")" && pwd)

case "${1:-}" in
  "") remove=no ;;
  --remove) remove=yes ;;
  *) echo "usage: ./install.sh [--remove]" >&2; exit 1 ;;
esac

for format in CLAP VST3; do
  [ "$format" = CLAP ] && target="$HOME/.clap" || target="$HOME/.vst3"
  [ "$remove" = yes ] || mkdir -p "$target"
  # Only ever touches the plugins that are in this package.
  for plugin in "$here/$format"/Beleth\ *; do
    rm -rf "$target/$(basename "$plugin")"
    [ "$remove" = yes ] || cp -R "$plugin" "$target/"
  done
  [ "$remove" = yes ] && echo "Removed from $target" || echo "Installed in $target"
done
[ "$remove" = yes ] || echo "Rescan plugins in your DAW to find them."
