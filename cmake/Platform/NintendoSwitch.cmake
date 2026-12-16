# Minimal CMake platform module for NintendoSwitch (devkitA64).
#
# The devkitPro platform module injects -ftls-model=local-exec into the link
# line, which libnx 4.12 switch.ld rejects on a PIE link. This module states
# only the platform facts needed by libultraship and its dependencies.

set(NINTENDO_SWITCH TRUE)
set(CMAKE_EXECUTABLE_SUFFIX .elf)
set(NX_ROOT "${DEVKITPRO}/libnx")
set(NX_PORTLIBS "${DEVKITPRO}/portlibs/switch")

set(CMAKE_C_STANDARD_LIBRARIES "-lnx -lm ${CMAKE_C_STANDARD_LIBRARIES}")
set(CMAKE_CXX_STANDARD_LIBRARIES "-lnx -lm ${CMAKE_CXX_STANDARD_LIBRARIES}")
