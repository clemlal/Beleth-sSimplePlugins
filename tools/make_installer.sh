#!/bin/bash
# SPDX-License-Identifier: MIT
# make_installer.sh <build folder> [<output folder>]: makes the macOS installer from a finished release build.
#
# It copies plugins into the plug-in folders of whoever runs it, and nothing else: no scripts, no background programs, no
# administrator password. Set INSTALLER_IDENTITY to a "Developer ID Installer" certificate to sign it.
set -euo pipefail
source_dir="$(cd "$(dirname "$0")/.." && pwd)"
build="${1:?usage: make_installer.sh <build folder> [<output folder>]}"
output="${2:-$source_dir/dist}"
version=$(sed -nE 's/^project\(.* VERSION ([0-9.]+).*/\1/p' "$source_dir/CMakeLists.txt")
expected=$(grep -c '^beleth_add_plugin(' "$source_dir/plugins/CMakeLists.txt")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$output" "$work/packages" "$work/resources"

add_format() {  # <id> <file extension> <folder in Library/Audio/Plug-Ins>
  local root="$work/$1" list="$work/$1.plist" count=0 bundle
  mkdir "$root"
  for bundle in "$build"/plugins/*."$2"; do
    codesign --verify --strict --deep "$bundle"
    # Hidden data, such as what iCloud adds, would break the signature on the other side.
    ditto --norsrc --noextattr --noacl "$bundle" "$root/$(basename "$bundle")"
    count=$((count + 1))
  done
  [ "$count" = "$expected" ] || { echo "make_installer.sh: $count of $expected .$2 plugins in $build" >&2; exit 1; }

  pkgbuild --analyze --root "$root" "$list" > /dev/null
  for ((i = 0; i < count; ++i)); do
    # Otherwise the installer looks for copies elsewhere, such as in a build folder, and updates those instead.
    /usr/libexec/PlistBuddy -c "Delete :$i:BundleIsRelocatable" "$list" > /dev/null 2>&1 || true
    /usr/libexec/PlistBuddy -c "Add :$i:BundleIsRelocatable bool false" "$list"
    # Going back to an older version has to work too.
    /usr/libexec/PlistBuddy -c "Set :$i:BundleIsVersionChecked false" "$list"
  done
  pkgbuild --root "$root" --component-plist "$list" --identifier "beleth.simpleplugins.installer.$1" \
           --version "$version" --install-location "/Library/Audio/Plug-Ins/$3" "$work/packages/$1.pkg" > /dev/null
}
add_format clap clap CLAP
add_format vst3 vst3 VST3
add_format au component Components

"$source_dir/tools/licences.sh" "$build" > "$work/resources/licences.txt"
cat > "$work/resources/welcome.txt" <<TEXT
This installs $expected simple audio plugins, version $version, for your user account.

They come in three formats: CLAP, VST3 and Audio Unit. If you are not sure which one your DAW uses, install them all. To leave one out, click Customize in a later step.

Quit your DAW first. To remove the plugins, delete the files that start with "Beleth" from the CLAP, VST3 and Components folders in Library/Audio/Plug-Ins, in your home folder.
TEXT
cat > "$work/distribution.xml" <<XML
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>Beleth's Simple Plugins</title>
  <welcome file="welcome.txt" mime-type="text/plain"/>
  <readme file="licences.txt" mime-type="text/plain"/>
  <options customize="allow" require-scripts="false" hostArchitectures="arm64,x86_64"/>
  <domains enable_anywhere="false" enable_currentUserHome="true" enable_localSystem="false"/>
  <allowed-os-versions><os-version min="11.0"/></allowed-os-versions>
  <choices-outline>
    <line choice="clap"/>
    <line choice="vst3"/>
    <line choice="au"/>
  </choices-outline>
  <choice id="clap" title="CLAP" description="For REAPER, Bitwig and others.">
    <pkg-ref id="beleth.simpleplugins.installer.clap"/>
  </choice>
  <choice id="vst3" title="VST3" description="For Cubase, Ableton Live, Studio One and most others.">
    <pkg-ref id="beleth.simpleplugins.installer.vst3"/>
  </choice>
  <choice id="au" title="Audio Unit" description="For Logic, GarageBand and Ableton Live.">
    <pkg-ref id="beleth.simpleplugins.installer.au"/>
  </choice>
  <pkg-ref id="beleth.simpleplugins.installer.clap" version="$version">clap.pkg</pkg-ref>
  <pkg-ref id="beleth.simpleplugins.installer.vst3" version="$version">vst3.pkg</pkg-ref>
  <pkg-ref id="beleth.simpleplugins.installer.au" version="$version">au.pkg</pkg-ref>
</installer-gui-script>
XML

installer="$output/Beleth-Simple-Plugins-$version-macOS.pkg"
sign=()
[ -z "${INSTALLER_IDENTITY:-}" ] || sign=(--sign "$INSTALLER_IDENTITY")
productbuild --distribution "$work/distribution.xml" --package-path "$work/packages" --resources "$work/resources" \
             ${sign[@]+"${sign[@]}"} "$installer" > /dev/null
echo "$installer"
