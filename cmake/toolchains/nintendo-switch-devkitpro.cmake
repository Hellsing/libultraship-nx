# Minimal devkitA64 Nintendo Switch toolchain for standalone libultraship builds.
#
# Uses the installed devkitA64 toolchain and portlibs without requiring
# aarch64-none-elf-pkg-config (the devkitPro CMake toolchain hard-fails when
# switch-pkg-config is absent) and without injecting -ftls-model=local-exec,
# which libnx 4.12's switch.ld rejects on a PIE link.

set(CMAKE_SYSTEM_NAME NintendoSwitch)
set(CMAKE_SYSTEM_VERSION 1)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

if(NOT DEFINED ENV{DEVKITPRO})
    message(FATAL_ERROR "DEVKITPRO is not set (for example C:/devkitPro or /opt/devkitpro)")
endif()
set(DEVKITPRO "$ENV{DEVKITPRO}")
file(TO_CMAKE_PATH "${DEVKITPRO}" DEVKITPRO)
set(NX_ROOT "${DEVKITPRO}/libnx")

set(_dkp_bin "${DEVKITPRO}/devkitA64/bin")
if(CMAKE_HOST_WIN32)
    set(_dkp_exe ".exe")
else()
    set(_dkp_exe "")
endif()
set(CMAKE_C_COMPILER   "${_dkp_bin}/aarch64-none-elf-gcc${_dkp_exe}")
set(CMAKE_CXX_COMPILER "${_dkp_bin}/aarch64-none-elf-g++${_dkp_exe}")
set(CMAKE_ASM_COMPILER "${_dkp_bin}/aarch64-none-elf-gcc${_dkp_exe}")
set(CMAKE_AR           "${_dkp_bin}/aarch64-none-elf-gcc-ar${_dkp_exe}")
set(CMAKE_RANLIB       "${_dkp_bin}/aarch64-none-elf-gcc-ranlib${_dkp_exe}")
set(CMAKE_NM           "${_dkp_bin}/aarch64-none-elf-nm${_dkp_exe}")
set(CMAKE_OBJCOPY      "${_dkp_bin}/aarch64-none-elf-objcopy${_dkp_exe}")
set(CMAKE_OBJDUMP      "${_dkp_bin}/aarch64-none-elf-objdump${_dkp_exe}")
set(CMAKE_STRIP        "${_dkp_bin}/aarch64-none-elf-strip${_dkp_exe}")
set(CMAKE_LINKER       "${_dkp_bin}/aarch64-none-elf-ld${_dkp_exe}")

set(CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/.." CACHE PATH
    "CMake module root containing Platform/NintendoSwitch.cmake" FORCE)

set(_nx_arch_flags "-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft")
set(CMAKE_C_FLAGS_INIT   "${_nx_arch_flags} -fPIE -ffunction-sections -fdata-sections")
set(CMAKE_CXX_FLAGS_INIT "${_nx_arch_flags} -fPIE -ffunction-sections -fdata-sections")
set(CMAKE_ASM_FLAGS_INIT "${_nx_arch_flags} -fPIE")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-specs=${NX_ROOT}/switch.specs")

set(CMAKE_FIND_ROOT_PATH
    "${DEVKITPRO}/devkitA64"
    "${DEVKITPRO}/libnx"
    "${DEVKITPRO}/portlibs/switch"
)
set(CMAKE_PREFIX_PATH
    "${DEVKITPRO}/portlibs/switch"
    "${DEVKITPRO}/libnx"
    ${CMAKE_PREFIX_PATH}
)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_FIND_PACKAGE_PREFER_CONFIG TRUE)
