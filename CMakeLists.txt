# SPDX-License-Identifier: Apache-2.0
#
# Zephyr RTOS Multi-Threaded Demo Application
# Target: nRF52840 DK (nrf52840dk_nrf52840)
#
# This CMakeLists.txt follows the standard Zephyr application build pattern.
# The find_package(Zephyr) call pulls in the entire Zephyr build system,
# which handles toolchain setup, devicetree compilation, Kconfig processing,
# and linking against the Zephyr kernel library.

cmake_minimum_required(VERSION 3.20.0)

# find_package(Zephyr) must come BEFORE project() — this is a Zephyr
# requirement. It sets up cross-compilation toolchain variables that
# project() needs.
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(zephyr_rtos_demo VERSION 1.0.0 LANGUAGES C)

# Add the include/ directory so headers can use #include "common.h"
# without relative paths.
target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Each module is a separate compilation unit. This keeps concerns separated
# and allows the linker to discard unused code if link-time optimization
# is enabled. The order here does not matter — the linker resolves symbols
# across all object files.
target_sources(app PRIVATE
    src/main.c
    src/gpio_module.c
    src/uart_module.c
    src/scheduler_module.c
    src/ipc_module.c
)
