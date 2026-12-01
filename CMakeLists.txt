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
# Needs: mm-rational (<mm/rational.hpp>) always, mm-gfx (<mm/gfx.hpp>) with
# MM_UI_GUI (and so with LAYER and DND). If a target mm::rational or mm::gfx
# exists it is linked; else set MM_UI_RATIONAL_INCLUDE_DIR / MM_UI_GFX_INCLUDE_DIR
# to the directory that holds mm/rational.hpp / mm/gfx.hpp. With none of them
# (and MM_UI_FETCH_DEPS on, the default) mm-rational and mm-gfx are fetched.
# mm::gfx brings Vulkan and SDL3.
#
# stb (stb_image.h, stb_truetype.h) is the git submodule third_party/stb. When
# it is not there (a source archive), MM_UI_GUI fetches stb at the pinned commit.

option(MM_UI_GUI "the window host: renderer, SDL3 input, dialogs, fonts (needs Vulkan and SDL3)" OFF)
option(MM_UI_HYPRLAND "Hyprland hints for the window host" OFF)
option(MM_UI_LAYER "layer surfaces (implies MM_UI_GUI; needs libwayland-client)" OFF)
option(MM_UI_DND "card drag and drop (implies MM_UI_GUI; needs libwayland-client)" OFF)
option(MM_UI_BUILD_IMPL "make the target mm::ui_impl (bodies compiled once)" ON)
option(MM_UI_FETCH_DEPS "fetch mm-rational, mm-gfx and (without the submodule) stb with FetchContent" ON)
set(MM_UI_RATIONAL_INCLUDE_DIR "" CACHE PATH "directory with mm/rational.hpp")
set(MM_UI_GFX_INCLUDE_DIR "" CACHE PATH "directory with mm/gfx.hpp")
set(mm_ui_stb_commit 6b5799bae8a1fe3792691ef4b72ae26434c3e799)

if(MM_UI_LAYER OR MM_UI_DND)
  set(MM_UI_GUI ON)
endif()

# The libraries that mm::ui needs: a target of the parent project wins, then an
# include directory that is given, else they are fetched.
if(MM_UI_FETCH_DEPS)
  include(FetchContent)
  if(NOT TARGET mm::rational AND NOT MM_UI_RATIONAL_INCLUDE_DIR)
    FetchContent_Declare(mm_rational GIT_REPOSITORY https://github.com/Miroaja/mm-rational.git GIT_TAG main)
    FetchContent_MakeAvailable(mm_rational)
  endif()
  if(MM_UI_GUI AND NOT TARGET mm::gfx AND NOT MM_UI_GFX_INCLUDE_DIR)
    FetchContent_Declare(mm_gfx GIT_REPOSITORY https://github.com/Miroaja/mm-gfx.git GIT_TAG main)
    FetchContent_MakeAvailable(mm_gfx)
  endif()
endif()

set(mm_ui_inc "${CMAKE_CURRENT_BINARY_DIR}/inc")
set(mm_ui_header "${mm_ui_inc}/mm/ui.hpp")
set(mm_ui_stb "${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb")
if(MM_UI_GUI AND NOT EXISTS "${mm_ui_stb}/stb_image.h")
  if(NOT MM_UI_FETCH_DEPS)
    message(FATAL_ERROR "mm-ui: third_party/stb is empty (git submodule update --init) and MM_UI_FETCH_DEPS is off")
  endif()
  FetchContent_Declare(mm_ui_stb GIT_REPOSITORY https://github.com/nothings/stb.git GIT_TAG ${mm_ui_stb_commit})
  FetchContent_MakeAvailable(mm_ui_stb)
  set(mm_ui_stb "${mm_ui_stb_SOURCE_DIR}")
endif()

file(GLOB mm_ui_fragments CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fragments/*.hpp")

add_custom_command(
  OUTPUT "${mm_ui_header}"
  COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tools/splice.sh" "${mm_ui_header}" "${CMAKE_CURRENT_SOURCE_DIR}"
  DEPENDS ${mm_ui_fragments} "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" "${CMAKE_CURRENT_SOURCE_DIR}/tools/splice.sh"
  COMMENT "mm::ui: splicing mm/ui.hpp"
  VERBATIM)

set(mm_ui_stb_copies "")
set(mm_ui_stb_names "")
if(MM_UI_GUI)
  set(mm_ui_stb_names stb_image.h stb_truetype.h LICENSE)
endif()
foreach(name ${mm_ui_stb_names})
  set(copy "${mm_ui_inc}/mm/ui/third_party/stb/${name}")
  add_custom_command(
    OUTPUT "${copy}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${mm_ui_stb}/${name}" "${copy}"
    DEPENDS "${mm_ui_stb}/${name}"
    VERBATIM)
  list(APPEND mm_ui_stb_copies "${copy}")
endforeach()

add_custom_target(mm_ui_header ALL DEPENDS "${mm_ui_header}" ${mm_ui_stb_copies})

# The part that both targets share: the header, the flags, the libraries.
add_library(mm_ui_base INTERFACE)
add_dependencies(mm_ui_base mm_ui_header)
target_include_directories(mm_ui_base INTERFACE "$<BUILD_INTERFACE:${mm_ui_inc}>")
target_compile_features(mm_ui_base INTERFACE cxx_std_23)

foreach(part GUI HYPRLAND LAYER DND)
  if(MM_UI_${part})
    target_compile_definitions(mm_ui_base INTERFACE MM_UI_${part})
  endif()
endforeach()

if(TARGET mm::rational)
  target_link_libraries(mm_ui_base INTERFACE mm::rational)
elseif(MM_UI_RATIONAL_INCLUDE_DIR)
  target_include_directories(mm_ui_base SYSTEM INTERFACE "${MM_UI_RATIONAL_INCLUDE_DIR}")
endif()

if(MM_UI_GUI)
  if(TARGET mm::gfx)
    target_link_libraries(mm_ui_base INTERFACE mm::gfx)
  elseif(MM_UI_GFX_INCLUDE_DIR)
    target_include_directories(mm_ui_base SYSTEM INTERFACE "${MM_UI_GFX_INCLUDE_DIR}")
    find_package(Vulkan REQUIRED)
    find_package(SDL3 REQUIRED)
    target_link_libraries(mm_ui_base INTERFACE Vulkan::Vulkan SDL3::SDL3)
  endif()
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
