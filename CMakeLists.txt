cmake_minimum_required(VERSION 3.19)

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" mm_ui_version LIMIT_COUNT 1)
project(mm_ui VERSION ${mm_ui_version} LANGUAGES CXX)

# mm::ui is the unified header <mm/ui.hpp>, made at build time from fragments/
# by tools/splice.sh (the same script that `make` uses).
#
#   FetchContent_Declare(mm_ui GIT_REPOSITORY <url> GIT_TAG <tag>)
#   FetchContent_MakeAvailable(mm_ui)
#   target_link_libraries(app PRIVATE mm::ui)        # header only: every function inline
#   target_link_libraries(app PRIVATE mm::ui_impl)   # declarations in the header, bodies compiled once
#
# Needs: mm-rational (<mm/rational.hpp>) always, mm-gfx (<mm/gfx.hpp>) for
# MM_UI_GFX and the parts that imply it. If a target mm::rational or mm::gfx
# exists it is linked; else set MM_UI_RATIONAL_INCLUDE_DIR / MM_UI_GFX_INCLUDE_DIR
# to the directory that holds mm/rational.hpp / mm/gfx.hpp. With none of them
# (and MM_UI_FETCH_DEPS on, the default) mm-rational and mm-gfx are fetched.

option(MM_UI_STB_FONT "stb_font, find_system_font, fontconfig_fallback" OFF)
option(MM_UI_GFX "the renderer for mm::gfx" OFF)
option(MM_UI_SDL "the SDL3 input glue" OFF)
option(MM_UI_GUI "the window host (SDL3 and Vulkan)" OFF)
option(MM_UI_HYPRLAND "Hyprland hints for the window host" OFF)
option(MM_UI_LAYER "layer surfaces (needs libwayland-client)" OFF)
option(MM_UI_DND "card drag and drop (needs libwayland-client)" OFF)
option(MM_UI_DIALOG "system file dialogs (SDL3)" OFF)
option(MM_UI_BUILD_IMPL "make the target mm::ui_impl (bodies compiled once)" ON)
option(MM_UI_FETCH_DEPS "fetch mm-rational and mm-gfx with FetchContent when they are not there" ON)
set(MM_UI_RATIONAL_INCLUDE_DIR "" CACHE PATH "directory with mm/rational.hpp")
set(MM_UI_GFX_INCLUDE_DIR "" CACHE PATH "directory with mm/gfx.hpp")

# The libraries that mm::ui needs: a target of the parent project wins, then an
# include directory that is given, else they are fetched.
set(mm_ui_needs_gfx OFF)
if(MM_UI_GFX OR MM_UI_SDL OR MM_UI_GUI OR MM_UI_LAYER OR MM_UI_DND)
  set(mm_ui_needs_gfx ON)
endif()
if(MM_UI_FETCH_DEPS)
  include(FetchContent)
  if(NOT TARGET mm::rational AND NOT MM_UI_RATIONAL_INCLUDE_DIR)
    FetchContent_Declare(mm_rational GIT_REPOSITORY https://github.com/Miroaja/mm-rational.git GIT_TAG main)
    FetchContent_MakeAvailable(mm_rational)
  endif()
  if(mm_ui_needs_gfx AND NOT TARGET mm::gfx AND NOT MM_UI_GFX_INCLUDE_DIR)
    FetchContent_Declare(mm_gfx GIT_REPOSITORY https://github.com/Miroaja/mm-gfx.git GIT_TAG main)
    FetchContent_MakeAvailable(mm_gfx)
  endif()
endif()

set(mm_ui_inc "${CMAKE_CURRENT_BINARY_DIR}/inc")
set(mm_ui_header "${mm_ui_inc}/mm/ui.hpp")
set(mm_ui_stb "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb")

file(GLOB mm_ui_fragments CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fragments/*.hpp")

add_custom_command(
  OUTPUT "${mm_ui_header}"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tools/splice.sh" "${mm_ui_header}" "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS ${mm_ui_fragments} "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" "${CMAKE_CURRENT_SOURCE_DIR}/tools/splice.sh"
  COMMENT "mm::ui: splicing mm/ui.hpp"
  VERBATIM)

set(mm_ui_stb_copies "")
foreach(name stb_image.h stb_truetype.h LICENSE)
  set(copy "${mm_ui_inc}/mm/ui/third_party/stb/${name}")
  add_custom_command(
    OUTPUT "${copy}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${mm_ui_stb}/${name}" "${copy}"
    DEPENDS "${mm_ui_stb}/${name}"
    VERBATIM)
  list(APPEND mm_ui_stb_copies "${copy}")
endforeach()

add_custom_target(mm_ui_header ALL DEPENDS "${mm_ui_header}" ${mm_ui_stb_copies})

# The part that both targets share: the header, the opt-in macros, the libraries.
add_library(mm_ui_base INTERFACE)
add_dependencies(mm_ui_base mm_ui_header)
target_include_directories(mm_ui_base INTERFACE "$<BUILD_INTERFACE:${mm_ui_inc}>")
target_compile_features(mm_ui_base INTERFACE cxx_std_23)

foreach(part STB_FONT GFX SDL GUI HYPRLAND LAYER DND DIALOG)
  if(MM_UI_${part})
    target_compile_definitions(mm_ui_base INTERFACE MM_UI_${part})
  endif()
endforeach()

if(TARGET mm::rational)
  target_link_libraries(mm_ui_base INTERFACE mm::rational)
elseif(MM_UI_RATIONAL_INCLUDE_DIR)
  target_include_directories(mm_ui_base SYSTEM INTERFACE "${MM_UI_RATIONAL_INCLUDE_DIR}")
endif()

if(mm_ui_needs_gfx)
  if(TARGET mm::gfx)
    target_link_libraries(mm_ui_base INTERFACE mm::gfx)
  elseif(MM_UI_GFX_INCLUDE_DIR)
    target_include_directories(mm_ui_base SYSTEM INTERFACE "${MM_UI_GFX_INCLUDE_DIR}")
  endif()
endif()

if(MM_UI_SDL OR MM_UI_GUI OR MM_UI_LAYER OR MM_UI_DND OR MM_UI_DIALOG)
  find_package(SDL3 REQUIRED)
  target_link_libraries(mm_ui_base INTERFACE SDL3::SDL3)
endif()

if(MM_UI_GUI OR MM_UI_LAYER OR MM_UI_DND)
  find_package(Vulkan REQUIRED)
  target_link_libraries(mm_ui_base INTERFACE Vulkan::Vulkan)
endif()

if(MM_UI_LAYER OR MM_UI_DND)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(mm_ui_wayland REQUIRED IMPORTED_TARGET wayland-client)
  target_link_libraries(mm_ui_base INTERFACE PkgConfig::mm_ui_wayland)
endif()

# Header only: zero setup, every function is inline.
add_library(mm_ui INTERFACE)
add_library(mm::ui ALIAS mm_ui)
target_link_libraries(mm_ui INTERFACE mm_ui_base)
target_compile_definitions(mm_ui INTERFACE MM_UI_HEADER_ONLY)

# Bodies compiled once, in this library; users see declarations only.
if(MM_UI_BUILD_IMPL)
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/mm_ui_impl.cpp"
       CONTENT "#define MM_UI_IMPLEMENTATION\n#include <mm/ui.hpp>\n")
  add_library(mm_ui_impl STATIC "${CMAKE_CURRENT_BINARY_DIR}/mm_ui_impl.cpp")
  add_library(mm::ui_impl ALIAS mm_ui_impl)
  target_link_libraries(mm_ui_impl PUBLIC mm_ui_base)
endif()
