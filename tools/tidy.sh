#!/bin/sh
# clang-tidy (bugprone, clang-analyzer, performance) over the unified header,
# through one small translation unit with the macros of the demo.
# Usage: tools/tidy.sh [extra clang-tidy arguments]. Needs `make unified` first.
# Only warnings in the product header are shown.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build=${BUILD:-$root/build}
tu=$build/tidy_tu.cpp
mkdir -p "$build"
cat > "$tu" <<'EOF'
#define MM_UI_GUI
#define MM_UI_STB_FONT
#define MM_UI_LAYER
#define MM_UI_DND
#define MM_UI_DIALOG
#include <mm/ui.hpp>
int main() { return 0; }
EOF
checks=${TIDY_CHECKS:-'-*,bugprone-*,clang-analyzer-*,performance-*,-bugprone-easily-swappable-parameters,-bugprone-narrowing-conversions,-bugprone-implicit-widening-of-multiplication-result,-bugprone-exception-escape,-bugprone-branch-clone,-performance-enum-size'}
exec clang-tidy -quiet -checks="$checks" \
  --header-filter="$build/inc/mm/ui\\.hpp" "$@" "$tu" -- \
  -std=c++23 -DMM_UI_HEADER_ONLY -I"$build/inc" -I"$root/fragments"
