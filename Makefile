PREFIX ?= /usr/local
INCLUDEDIR ?= $(PREFIX)/include/mm
CXX ?= g++
GFX ?= ../mm-gfx
BUILD ?= build

WARN := -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow \
        -Wold-style-cast -Wcast-align -Wnull-dereference -Wdouble-promotion \
        -Wformat=2 -Wnon-virtual-dtor -Woverloaded-virtual -Wuseless-cast \
        -Wfloat-equal -Werror
# clang: the same set minus the options only GCC has. `make CXX=clang++ BUILD=build_clang PCH=0 check`.
ifneq ($(findstring clang,$(shell $(CXX) --version 2>/dev/null | head -1)),)
WARN := $(filter-out -Wuseless-cast,$(WARN)) -Wno-unknown-warning-option
endif
CXXFLAGS ?= -O2
CXXSTD_BASE := -std=c++23
# Everything is built header-only (inline) except the split tests: see "Implementation flag".
CXXSTD := $(CXXSTD_BASE) -DMM_UI_HEADER_ONLY

FRAGMENTS := math anim input shortcut layout dock layout_save draw damage text image data_view plot context color_font stb_font hyprland shaders gfx sdl layer dnd dialog gui
FRAGMENT_FILES := $(FRAGMENTS:%=fragments/%.hpp)

# stb is a pinned git submodule (third_party/stb). The product does not contain
# it: it includes the files installed next to it, in mm/ui/third_party/stb/,
# with the licence. The same copy is made in the build directory for the tests.
STB_FILES := stb_image.h stb_truetype.h LICENSE
STB_SOURCES := $(STB_FILES:%=third_party/stb/%)
STB_DIR := $(BUILD)/inc/mm/ui/third_party/stb
STB_COPIES := $(STB_FILES:%=$(STB_DIR)/%)

$(STB_DIR)/%: third_party/stb/%
	@test -f $< || { echo "stb is missing: git submodule update --init"; exit 1; }
	@mkdir -p $(dir $@)
	cp $< $@

# The renderer includes <mm/gfx.hpp>. The unified gfx header is copied here.
GFX_INC := $(BUILD)/inc
GFX_HEADER := $(GFX_INC)/mm/gfx.hpp
RATIONAL ?= ../mm-rational
RATIONAL_HEADER := $(GFX_INC)/mm/rational.hpp

# The unified header: what a user includes as <mm/ui.hpp>.
UNIFIED := $(GFX_INC)/mm/ui.hpp

# mm::rational from the sibling directory, not an installed copy.
$(RATIONAL_HEADER): $(RATIONAL)/rational.hpp
	@mkdir -p $(dir $@)
	cp $< $@

# A virtual pointer for the headless sway of `make windows` (needs wayland-scanner
# and libwayland-client; without them the checks that press the grip are skipped).
$(BUILD)/vp: tools/vpointer.c tools/wlr-virtual-pointer-unstable-v1.xml
	@mkdir -p $(BUILD)
	-wayland-scanner client-header tools/wlr-virtual-pointer-unstable-v1.xml $(BUILD)/wlr-virtual-pointer-unstable-v1-client-protocol.h && \
	 wayland-scanner private-code tools/wlr-virtual-pointer-unstable-v1.xml $(BUILD)/wlr_vp.c && \
	 $(CC) -Wall -I$(BUILD) tools/vpointer.c $(BUILD)/wlr_vp.c -o $@ -lwayland-client

# A virtual keyboard for the same headless sway (hand-written protocol, libxkbcommon).
$(BUILD)/vk: tools/vkeyboard.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) $< -o $@ -lwayland-client -lxkbcommon

# Precompiled headers: the unified header is big and most of the compile time
# of a small test is parsing it. A PCH is only valid for the same macros and
# flags, so each (macros, flags) pair that a target uses has its own. A target
# adds `-include $(PCHDIR)/NAME.hpp` and depends on `$(PCHDIR)/NAME.hpp.gch`.
# GCC falls back to the plain header if a .gch does not fit, so a mismatch
# only costs time. `make PCH=0` turns them off.
PCH ?= 1
PCHDIR := $(BUILD)/pch
SAN_FLAGS := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined

# pch_rule(name, macros, flags)
define pch_rule
$$(PCHDIR)/$(1).hpp: Makefile
	@mkdir -p $$(PCHDIR)
	@{ $(foreach m,$(2),printf '#define $(m)\n';) printf '#include <mm/ui.hpp>\n'; } > $$@
$$(PCHDIR)/$(1).hpp.gch: $$(PCHDIR)/$(1).hpp $$(UNIFIED)
	$$(CXX) $$(CXXSTD) $(3) $$(WARN) -I$$(GFX_INC) -x c++-header $$< -o $$@
endef

PCH_CORE := core
PCH_FLAGS_core := $(CXXFLAGS)
$(eval $(call pch_rule,core,,$$(CXXFLAGS)))
$(eval $(call pch_rule,core_san,,$$(SAN_FLAGS)))
$(eval $(call pch_rule,core_bench,,-O3 -march=native -DNDEBUG))
$(eval $(call pch_rule,test_ui,MM_UI_SDL MM_UI_HYPRLAND,$$(CXXFLAGS)))
$(eval $(call pch_rule,text,MM_UI_STB_FONT,$$(CXXFLAGS)))
$(eval $(call pch_rule,text_san,MM_UI_STB_FONT,$$(SAN_FLAGS)))
$(eval $(call pch_rule,demo,MM_UI_GUI MM_UI_HYPRLAND MM_UI_LAYER MM_UI_DND,$$(CXXFLAGS)))
$(eval $(call pch_rule,probe,MM_UI_GUI MM_UI_LAYER MM_UI_DND,$$(CXXFLAGS)))

# pch_use(name): the prerequisite and the option of a target.
ifeq ($(PCH),1)
pch_dep = $(PCHDIR)/$(1).hpp.gch
pch_opt = -include $(PCHDIR)/$(1).hpp
else
pch_dep =
pch_opt =
endif

.PHONY: all check check-clang check-debug fuzz fuzz-quick windows bench demo run unified install uninstall clean

all: check

$(GFX_HEADER): $(wildcard $(GFX)/*.hpp) $(GFX)/Makefile
	$(MAKE) -C $(GFX) unified BUILD=$(abspath $(BUILD))/gfx
	@mkdir -p $(dir $@)
	cp $(BUILD)/gfx/gfx.hpp $(BUILD)/gfx/gfx_null.hpp $(dir $@)

$(BUILD)/test_ui: tests/test_ui.cpp $(UNIFIED) $(call pch_dep,test_ui)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,test_ui) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3

# The demo has every optional part on, Hyprland hints too (they do nothing
# on another compositor).
$(BUILD)/demo: examples/demo.cpp $(UNIFIED) $(call pch_dep,demo)
	$(CXX) $(CXXSTD) $(call pch_opt,demo) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3 -lvulkan -lwayland-client

$(BUILD)/probe: examples/probe.cpp $(UNIFIED) $(call pch_dep,probe)
	$(CXX) $(CXXSTD) $(call pch_opt,probe) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3 -lvulkan -lwayland-client

# -Wno-maybe-uninitialized: GCC reports the optional buffers of the renderer as
# uninitialised with the null backend (the Vulkan build has no such message).
$(BUILD)/test_renderer: tests/test_renderer.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -Wno-maybe-uninitialized -I$(GFX_INC) $< -o $@

$(BUILD)/test_text: tests/test_text.cpp tests/test_png_data.hpp $(UNIFIED) $(call pch_dep,text)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,text) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_layout_fuzz: tests/test_layout_fuzz.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_context_fuzz: tests/test_context_fuzz.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

# The same with AddressSanitizer and UBSan: many more seeds.
$(BUILD)/test_context_fuzz_san: tests/test_context_fuzz.cpp $(UNIFIED) $(call pch_dep,core_san)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core_san) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined $(WARN) -I$(GFX_INC) $< -o $@

# The text tests (PNG decoder fuzz, damaged fonts, clusters) under the sanitizers.
$(BUILD)/test_text_san: tests/test_text.cpp tests/test_png_data.hpp $(UNIFIED) $(call pch_dep,text_san)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,text_san) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined $(WARN) -I$(GFX_INC) $< -o $@

# One feature per seed. `make fuzz FEATURE=menus` runs one feature only (the seeds all use it).
# `make fuzz-quick` is the context fuzz alone with fewer seeds.
fuzz-quick: $(BUILD)/test_context_fuzz_san
	$(BUILD)/test_context_fuzz_san 70 60 $(FEATURE)

fuzz: $(BUILD)/test_context_fuzz_san $(BUILD)/test_text_san
	$(BUILD)/test_text_san
	$(BUILD)/test_context_fuzz_san 400 80 $(FEATURE)

$(BUILD)/bench_layout: tests/bench_layout.cpp $(UNIFIED) $(call pch_dep,core_bench)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core_bench) -O3 -march=native -DNDEBUG $(WARN) -I$(GFX_INC) $< -o $@

bench: $(BUILD)/bench_layout
	$(BUILD)/bench_layout

# One header from the dev headers (quoted includes between them are dropped).
# The user flags are MM_UI_GUI, MM_UI_HYPRLAND, MM_UI_LAYER, MM_UI_DND (see
# tools/splice.sh). The parts that MM_UI_GUI turns on (MM_UI_GFX, MM_UI_SDL,
# MM_UI_DIALOG, MM_UI_STB_FONT, MM_UI_COLOR_FONT) are internal: tests define
# one alone to use it without a window. The stb headers are not spliced in:
# see STB_FILES.
STRIP := -e '/^[[:space:]]*\#pragma once/d' -e '/^[[:space:]]*\#include "[a-z_]*\.hpp"/d'
unified: $(UNIFIED) $(BUILD)/compile_commands.json

# For clangd (.clangd points at it): every fragment, test and example with the
# include path of the final product.
$(BUILD)/compile_commands.json: tools/compdb.sh $(wildcard fragments/*.hpp tests/*.cpp examples/*.cpp)
	tools/compdb.sh $(abspath $@)

$(UNIFIED): $(FRAGMENT_FILES) $(STB_COPIES) $(GFX_HEADER) $(RATIONAL_HEADER) Makefile VERSION tools/splice.sh
	@tools/splice.sh $@ $(CURDIR)

# The unified header, used the way a program does: with the core only, and
# with every part (a compile and link check; the window host is not run).
$(BUILD)/test_damage: tests/test_damage.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_clip: tests/test_clip.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_shortcut: tests/test_shortcut.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_stability: tests/test_stability.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_modal: tests/test_modal.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_fgroups: tests/test_fgroups.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_debug: tests/test_debug.cpp $(UNIFIED) $(call pch_dep,core)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_dialog: tests/test_dialog.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3 -pthread

$(BUILD)/test_layer: tests/test_layer.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3 -lvulkan -lwayland-client

$(BUILD)/test_unified_core: tests/test_unified.cpp $(UNIFIED) $(call pch_dep,core)
	$(CXX) $(CXXSTD) $(call pch_opt,core) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_unified_full: tests/test_unified.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) -DMM_UI_HYPRLAND -DMM_UI_GUI -DMM_UI_LAYER -DMM_UI_DND $< -o $@ -lSDL3 -lvulkan -lwayland-client

# Two translation units: one defines MM_UI_IMPLEMENTATION, the other sees
# declarations only. Once with the core, once with every part.
SPLIT_FULL_FLAGS := -DMM_UI_HYPRLAND -DMM_UI_GUI -DMM_UI_LAYER -DMM_UI_DND
$(BUILD)/split_a.o: tests/test_split_a.cpp tests/test_split.hpp $(UNIFIED)
	$(CXX) $(CXXSTD_BASE) $(CXXFLAGS) $(WARN) -I$(GFX_INC) -c $< -o $@
$(BUILD)/split_b.o: tests/test_split_b.cpp tests/test_split.hpp $(UNIFIED)
	$(CXX) $(CXXSTD_BASE) $(CXXFLAGS) $(WARN) -I$(GFX_INC) -c $< -o $@
$(BUILD)/test_split: $(BUILD)/split_a.o $(BUILD)/split_b.o
	$(CXX) $^ -o $@
$(BUILD)/split_a_full.o: tests/test_split_a.cpp tests/test_split.hpp $(UNIFIED)
	$(CXX) $(CXXSTD_BASE) $(CXXFLAGS) $(WARN) $(SPLIT_FULL_FLAGS) -I$(GFX_INC) -c $< -o $@
$(BUILD)/split_b_full.o: tests/test_split_b.cpp tests/test_split.hpp $(UNIFIED)
	$(CXX) $(CXXSTD_BASE) $(CXXFLAGS) $(WARN) $(SPLIT_FULL_FLAGS) -I$(GFX_INC) -c $< -o $@
$(BUILD)/test_split_full: $(BUILD)/split_a_full.o $(BUILD)/split_b_full.o
	$(CXX) $^ -o $@ -lSDL3 -lvulkan -lwayland-client

# Parse time of a file that only includes the header, in each mode.
.PHONY: parse-time
parse-time: $(UNIFIED)
	tools/parse_time.sh $(GFX_INC)

# Core test, and a compile check of the renderer and the demo.
check: $(BUILD)/compile_commands.json $(BUILD)/test_ui $(BUILD)/test_renderer $(BUILD)/test_text $(BUILD)/test_layout_fuzz $(BUILD)/test_context_fuzz $(BUILD)/demo $(BUILD)/probe $(BUILD)/test_unified_core $(BUILD)/test_unified_full $(BUILD)/test_layer $(BUILD)/test_damage $(BUILD)/test_clip $(BUILD)/test_dialog $(BUILD)/test_shortcut $(BUILD)/test_debug $(BUILD)/test_stability $(BUILD)/test_modal $(BUILD)/test_fgroups $(BUILD)/test_split $(BUILD)/test_split_full
	$(BUILD)/test_ui
	$(BUILD)/test_renderer
	$(BUILD)/test_text
	$(BUILD)/test_layout_fuzz
	$(BUILD)/test_context_fuzz
	$(BUILD)/test_unified_core
	$(BUILD)/test_unified_full
	$(BUILD)/test_layer
	$(BUILD)/test_dialog
	$(BUILD)/test_damage
	$(BUILD)/test_clip
	$(BUILD)/test_shortcut
	$(BUILD)/test_debug
	$(BUILD)/test_stability
	$(BUILD)/test_modal
	$(BUILD)/test_fgroups
	$(BUILD)/test_split
	$(BUILD)/test_split_full

# The same tests with clang (own build directory, no PCH).
check-clang:
	$(MAKE) CXX=clang++ BUILD=build_clang PCH=0 check

# The same tests at -O0 under AddressSanitizer and UBSan, with the checks of
# libstdc++ (_GLIBCXX_ASSERTIONS and the debug containers). Own build directory.
DEBUG_FLAGS := -O0 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -D_GLIBCXX_ASSERTIONS -D_GLIBCXX_DEBUG
check-debug:
	$(MAKE) BUILD=build_debug CXXFLAGS='$(DEBUG_FLAGS)' check

demo: $(BUILD)/demo $(BUILD)/probe

# The tests that need windows, in a headless sway of their own.
windows: $(BUILD)/demo $(BUILD)/probe $(BUILD)/vp $(BUILD)/vk
	tests/windows_test.sh

run: $(BUILD)/demo
	$(BUILD)/demo

install: $(UNIFIED) $(STB_COPIES)
	install -d $(DESTDIR)$(INCLUDEDIR)/ui/third_party/stb
	install -m 644 $(UNIFIED) $(DESTDIR)$(INCLUDEDIR)/ui.hpp
	install -m 644 $(STB_COPIES) $(DESTDIR)$(INCLUDEDIR)/ui/third_party/stb/

uninstall:
	rm -f $(DESTDIR)$(INCLUDEDIR)/ui.hpp
	rm -rf $(DESTDIR)$(INCLUDEDIR)/ui

clean:
	rm -rf $(BUILD)
