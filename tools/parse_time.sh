#!/bin/bash
# Parse time (-fsyntax-only, user + system seconds, best of 3) of a file that
# only includes <mm/ui.hpp>: header-only, implementation, declarations only.
# Usage: tools/parse_time.sh [include dir of the product, default build/inc]
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
inc=${1:-$root/build/inc}
cxx=${CXX:-g++}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
printf '#include <mm/ui.hpp>\n' > "$tmp/core.cpp"
printf '#define MM_UI_GUI\n#define MM_UI_STB_FONT\n#define MM_UI_HYPRLAND\n#define MM_UI_LAYER\n#define MM_UI_DND\n#include <mm/ui.hpp>\n' > "$tmp/full.cpp"
best() {  # file flags
  local b=999 t
  for _ in 1 2 3; do
    TIMEFORMAT='%U %S'
    t=$( { time $cxx -std=c++23 $2 -fsyntax-only -I"$inc" "$tmp/$1" > /dev/null 2>&1; } 2>&1 )
    t=$(echo "$t" | awk '{printf "%.2f", $1 + $2}')
    b=$(echo "$t $b" | awk '{print ($1 < $2) ? $1 : $2}')
  done
  echo "$b"
}
printf '%-6s %-16s %s\n' file mode seconds
for f in core full; do
  for m in MM_UI_HEADER_ONLY MM_UI_IMPLEMENTATION none; do
    flag="-D$m"
    [ "$m" = none ] && flag=""
    printf '%-6s %-16s %s\n' "$f" "$m" "$(best $f.cpp "$flag")"
  done
done
