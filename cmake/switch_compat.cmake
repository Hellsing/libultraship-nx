# NintendoSwitch platform compatibility applied before FetchContent dependencies.
#
# Kept in the SDK so any NintendoSwitch consumer gets the same generic
# toolchain/dependency compatibility without project-specific workarounds:
#   * devkitPro include/library search roots for libnx, portlibs and deko3d;
#   * POSIX/GNU feature macros required by spdlog and other dependencies;
#   * Annex K memcpy_s/strncpy_s shims required by libzip (newlib has no Annex K);
#   * cross-compilation detection overrides for macOS-only clonefile features.
# Applied before cmake/dependencies/common.cmake so FetchContent packages see
# the compile definitions/options and cache variables.

if(NOT DEFINED DEVKITPRO)
    if(DEFINED ENV{DEVKITPRO})
        set(DEVKITPRO "$ENV{DEVKITPRO}")
    else()
        message(FATAL_ERROR "DEVKITPRO must be set for NintendoSwitch builds")
    endif()
endif()
file(TO_CMAKE_PATH "${DEVKITPRO}" DEVKITPRO)

include_directories(
    "${DEVKITPRO}/libnx/include"
    "${DEVKITPRO}/portlibs/switch/include"
)
link_directories(
    "${DEVKITPRO}/libnx/lib"
    "${DEVKITPRO}/portlibs/switch/lib"
)

# Minimal toolchains may not define the platform identity macro themselves;
# devkitPro's Platform/NintendoSwitch.cmake defines it as well (duplicates are
# harmless).
add_compile_definitions(__SWITCH__ _POSIX_C_SOURCE=200809L _GNU_SOURCE)

# libzip unconditionally uses Annex K memcpy_s; newlib on Horizon does not
# implement Annex K. Force-include the bounds-checked shim for the dependency
# tree created below.
set(_LUS_ANNEX_K_HEADER "${CMAKE_CURRENT_LIST_DIR}/compat/annex_k.h")
add_compile_options(-include "${_LUS_ANNEX_K_HEADER}")

# Cross-compiled check_function_exists passes any implicitly-declared symbol
# because the try-compile links nothing. clonefile and FICLONERANGE are
# macOS-only; disable them explicitly for Horizon before libzip is configured.
set(HAVE_CLONEFILE 0 CACHE INTERNAL "clonefile is not available on Horizon" FORCE)
set(HAVE_FICLONERANGE 0 CACHE INTERNAL "FICLONERANGE is not available on Horizon" FORCE)
