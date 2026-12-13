# core-installer - graphical installer for Ubuntu Core disk images
#
# M1: build LVGL (vendored) + a trivial DRM "hello" app to validate the
# toolchain end-to-end inside the test VM.
#
# Build:
#   cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
#   cmake --build build
#
# The vendored lv_port_linux tree is NOT built as a project (its CMake only
# compiles backend glue in Kconfig/installed-LVGL mode). We add LVGL's own
# CMake directly and use LVGL's built-in DRM + evdev drivers.

cmake_minimum_required(VERSION 3.16)

project(core_installer
    VERSION 0.1.0
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# Keep build output tidy.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

#---- LVGL (vendored) ----------------------------------------------------
# LV_BUILD_CONF_DIR points at src/ui (holds lv_conf.h); LVGL's CMake then
# defines LV_CONF_INCLUDE_SIMPLE and adds the dir to the include path.
# Kconfig tooling stays off (LV_BUILD_USE_KCONFIG defaults to OFF).
set(LV_BUILD_CONF_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/ui CACHE PATH
    "Directory containing lv_conf.h")
set(LV_BUILD_INSTALL OFF CACHE BOOL "" FORCE)

# LVGL resolves its optional external dependencies (libdrm, gbm, ...) from
# CONFIG_LV_* CMake variables, which are only auto-populated on the Kconfig
# path. Since we configure via lv_conf.h, set the ones we need explicitly so
# dependencies/drm.cmake runs and links libdrm for us. These must be CACHE
# variables because LVGL's option() calls (CMP0077 unset) would otherwise
# clear normal variables of the same name.
set(CONFIG_LV_USE_LINUX_DRM ON CACHE BOOL "" FORCE)

# ThorVG (vector graphics) is not needed for the installer UI; keep it off
# so we don't drag in a C++ toolchain dependency.
set(CONFIG_LV_USE_THORVG OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)

add_subdirectory(third_party/lv_port_linux/lvgl EXCLUDE_FROM_ALL)

#---- core-installer app --------------------------------------------------
add_executable(core-installer
    src/main.c)

target_link_libraries(core-installer PRIVATE lvgl::lvgl)

target_compile_options(core-installer PRIVATE
    -Wall -Wextra -Wno-unused-parameter)