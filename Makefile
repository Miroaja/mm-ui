PREFIX ?= /usr/local
INCLUDEDIR ?= $(PREFIX)/include/mm
CXX ?= g++
GFX ?= ../mm-gfx
BUILD ?= build

WARN := -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow \
        -Wold-style-cast -Wcast-align -Wnull-dereference -Wdouble-promotion \
        -Wformat=2 -Wnon-virtual-dtor -Woverloaded-virtual -Wuseless-cast \
        -Wfloat-equal -Werror
CXXFLAGS ?= -O2
CXXSTD := -std=c++23

FRAGMENTS := math anim input layout dock draw damage text context color_font stb_font hyprland shaders gfx sdl layer dnd gui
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

.PHONY: all check fuzz windows bench demo run unified install uninstall clean

all: check

$(GFX_HEADER): $(wildcard $(GFX)/*.hpp) $(GFX)/Makefile
	$(MAKE) -C $(GFX) unified BUILD=$(abspath $(BUILD))/gfx
	@mkdir -p $(dir $@)
	cp $(BUILD)/gfx/gfx.hpp $@

$(BUILD)/test_ui: tests/test_ui.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3

# The demo has every optional part on, Hyprland hints too (they do nothing
# on another compositor).
$(BUILD)/demo: examples/demo.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -DMM_UI_HYPRLAND -I$(GFX_INC) $< -o $@ -lSDL3 -lvulkan

$(BUILD)/probe: examples/probe.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3 -lvulkan -lwayland-client

# -Wno-maybe-uninitialized: GCC reports the optional buffers of the renderer as
# uninitialised with the null backend (the Vulkan build has no such message).
$(BUILD)/test_renderer: tests/test_renderer.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -Wno-maybe-uninitialized -DMM_GFX_NULL -I$(GFX_INC) $< -o $@

$(BUILD)/test_text: tests/test_text.cpp tests/test_png_data.hpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_layout_fuzz: tests/test_layout_fuzz.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_context_fuzz: tests/test_context_fuzz.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

# The same with AddressSanitizer and UBSan: many more seeds.
$(BUILD)/test_context_fuzz_san: tests/test_context_fuzz.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined $(WARN) -I$(GFX_INC) $< -o $@

# The text tests (PNG decoder fuzz, damaged fonts, clusters) under the sanitizers.
$(BUILD)/test_text_san: tests/test_text.cpp tests/test_png_data.hpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined $(WARN) -I$(GFX_INC) $< -o $@

fuzz: $(BUILD)/test_context_fuzz_san $(BUILD)/test_text_san
	$(BUILD)/test_text_san
	$(BUILD)/test_context_fuzz_san 400 80

$(BUILD)/bench_layout: tests/bench_layout.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) -O3 -march=native -DNDEBUG $(WARN) -I$(GFX_INC) $< -o $@

bench: $(BUILD)/bench_layout
	$(BUILD)/bench_layout

# One header from the dev headers (quoted includes between them are dropped).
# The parts are opt-in: MM_UI_STB_FONT, MM_UI_HYPRLAND, MM_UI_GFX, MM_UI_SDL,
# MM_UI_GUI (the window host: it needs and selects the Vulkan and SDL3 parts
# of mm::gfx). The stb headers are not spliced in: see STB_FILES.
STRIP := -e '/^[[:space:]]*\#pragma once/d' -e '/^[[:space:]]*\#include "[a-z_]*\.hpp"/d'
unified: $(UNIFIED) $(BUILD)/compile_commands.json

# For clangd (.clangd points at it): every fragment, test and example with the
# include path of the final product.
$(BUILD)/compile_commands.json: tools/compdb.sh $(wildcard fragments/*.hpp tests/*.cpp examples/*.cpp)
	tools/compdb.sh $(abspath $@)

$(UNIFIED): $(FRAGMENT_FILES) $(STB_COPIES) $(GFX_HEADER) $(RATIONAL_HEADER) Makefile
	@mkdir -p $(dir $@)
	@{ \
	  printf '%s\n' '#pragma once' '' \
	    '// Generated by make from the headers of mm-ui. Do not edit.' \
	    '// Define before the first include what you use of it (the core, with the' \
	    '// layout, the context, the text and the draw list, is always there):' \
	    '//   MM_UI_STB_FONT  stb_font, find_system_font, fontconfig_fallback (implies' \
	    '//                   MM_UI_COLOR_FONT)' \
	    '//   MM_UI_COLOR_FONT  png::decode (stb_image inside) and color_font (CBDT/CBLC emoji)' \
	    '//   MM_UI_GFX       the renderer for mm::gfx (define a backend of mm::gfx too)' \
	    '//   MM_UI_SDL      the SDL3 input glue' \
	    '//   MM_UI_GUI       the window host (needs Vulkan and SDL3; selects both, and' \
	    '//                   implies MM_UI_GFX and MM_UI_SDL)' \
	    '//   MM_UI_HYPRLAND  opt-in Hyprland hints for the window host' \
	    '//   MM_UI_LAYER     layer surfaces (bars, panels, overlays; needs libwayland-client' \
	    '//                   to link; implies MM_UI_GUI)' \
	    '//   MM_UI_DND       drag a card (a torn-off pane) onto the dock space of its window,' \
	    '//                   by a drag of the window system (Wayland; needs libwayland-client' \
	    '//                   to link; implies MM_UI_GUI)' ''; \
	  printf '%s\n' '#if (defined(MM_UI_LAYER) || defined(MM_UI_DND)) && !defined(MM_UI_GUI)' '#define MM_UI_GUI' '#endif' ''; \
	  printf '%s\n' '#if defined(MM_UI_GUI)' '#ifndef MM_GFX_VULKAN' '#define MM_GFX_VULKAN' '#endif' \
	    '#ifndef MM_GFX_SDL' '#define MM_GFX_SDL' '#endif' '#ifndef MM_UI_GFX' '#define MM_UI_GFX' '#endif' \
	    '#ifndef MM_UI_SDL' '#define MM_UI_SDL' '#endif' '#include <vulkan/vulkan.h>' \
	    '#include <SDL3/SDL.h>' '#endif' ''; \
	  for f in fragments/math.hpp fragments/anim.hpp fragments/input.hpp fragments/layout.hpp fragments/dock.hpp fragments/draw.hpp fragments/damage.hpp fragments/text.hpp fragments/context.hpp; do \
	    sed $(STRIP) $$f; printf '\n'; \
	  done; \
	  printf '#if defined(MM_UI_STB_FONT) || defined(MM_UI_COLOR_FONT)\n'; \
	  sed $(STRIP) -e 's|\#include "\.\./third_party/stb/\(.*\)"|\#include "ui/third_party/stb/\1"|' fragments/color_font.hpp; \
	  printf '#endif\n\n#if defined(MM_UI_STB_FONT)\n'; \
	  sed $(STRIP) -e 's|\#include "\.\./third_party/stb/\(.*\)"|\#include "ui/third_party/stb/\1"|' fragments/stb_font.hpp; \
	  printf '#endif\n\n#if defined(MM_UI_HYPRLAND)\n'; \
	  sed $(STRIP) fragments/hyprland.hpp; \
	  printf '#endif\n\n#if defined(MM_UI_GFX)\n'; \
	  sed $(STRIP) fragments/shaders.hpp; sed $(STRIP) fragments/gfx.hpp; \
	  printf '#endif\n\n#if defined(MM_UI_SDL)\n'; \
	  sed $(STRIP) fragments/sdl.hpp; \
	  printf '#endif\n\n#if defined(MM_UI_LAYER)\n'; \
	  sed $(STRIP) fragments/layer.hpp; \
	  printf '#endif\n\n#if defined(MM_UI_DND)\n'; \
	  sed $(STRIP) fragments/dnd.hpp; \
	  printf '#endif\n\n#if defined(MM_UI_GUI)\n'; \
	  sed $(STRIP) fragments/gui.hpp; \
	  printf '#endif\n'; \
	} > $@

# The unified header, used the way a program does: with the core only, and
# with every part (a compile and link check; the window host is not run).
$(BUILD)/test_damage: tests/test_damage.cpp $(UNIFIED)
	@mkdir -p $(BUILD)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_layer: tests/test_layer.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@ -lSDL3 -lvulkan -lwayland-client

$(BUILD)/test_unified_core: tests/test_unified.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) $< -o $@

$(BUILD)/test_unified_full: tests/test_unified.cpp $(UNIFIED)
	$(CXX) $(CXXSTD) $(CXXFLAGS) $(WARN) -I$(GFX_INC) -DMM_UI_STB_FONT -DMM_UI_HYPRLAND -DMM_UI_GUI -DMM_UI_LAYER -DMM_UI_DND $< -o $@ -lSDL3 -lvulkan -lwayland-client

# Core test, and a compile check of the renderer and the demo.
check: $(BUILD)/compile_commands.json $(BUILD)/test_ui $(BUILD)/test_renderer $(BUILD)/test_text $(BUILD)/test_layout_fuzz $(BUILD)/test_context_fuzz $(BUILD)/demo $(BUILD)/probe $(BUILD)/test_unified_core $(BUILD)/test_unified_full $(BUILD)/test_layer $(BUILD)/test_damage
	$(BUILD)/test_ui
	$(BUILD)/test_renderer
	$(BUILD)/test_text
	$(BUILD)/test_layout_fuzz
	$(BUILD)/test_context_fuzz
	$(BUILD)/test_unified_core
	$(BUILD)/test_unified_full
	$(BUILD)/test_layer
	$(BUILD)/test_damage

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
