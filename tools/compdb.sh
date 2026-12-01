#!/bin/sh
# Writes build/compile_commands.json for clangd: the fragments (as headers),
# the tests and the examples, with absolute paths. They all see the final
# product <mm/ui.hpp> in build/inc. Run by make (`make unified`).
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/build/compile_commands.json}
base="c++ -std=c++23 -DMM_UI_HEADER_ONLY -Wall -Wextra -Wpedantic -I$root/build/inc -I$root/fragments"
mkdir -p "$(dirname "$out")"
first=1
entry() {  # file extra-flags
  [ $first -eq 1 ] || printf ',\n'
  first=0
  printf '  {"directory": "%s", "file": "%s", "command": "%s %s -c %s"}' "$root" "$1" "$base" "$2" "$1"
}
{
  printf '[\n'
  for f in "$root"/fragments/*.hpp; do
    entry "$f" "-xc++-header -DMM_UI_GUI -DMM_UI_HYPRLAND -DMM_UI_LAYER -DMM_UI_DND"
  done
  for f in "$root"/tests/*.cpp "$root"/examples/*.cpp; do
    case $f in
      */test_renderer.cpp) flags="-DMM_UI_GFX" ;;
      */demo.cpp) flags="-DMM_UI_HYPRLAND" ;;
      */test_unified.cpp) flags="-DMM_UI_GUI -DMM_UI_HYPRLAND -DMM_UI_LAYER -DMM_UI_DND" ;;
      *) flags="" ;;
    esac
    entry "$f" "$flags"
  done
  printf '\n]\n'
} > "$out"
