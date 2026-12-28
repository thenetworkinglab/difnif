# DifNif USB chip firmware (RP2040 on Rev P3, or a Pico wired to Rev P2)
#
# Copyright (c) 2026 thenetworkinglab
# SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
cmake_minimum_required(VERSION 3.13)

# Rev P3's RP2040 has the Pico's flash size and LED pin, so "pico" is right
# for both; REV_P3 adds what only Rev P3 has
set(PICO_BOARD pico CACHE STRING "Board type")
option(REV_P3 "For the RP2040 on Rev P3: the SD card as a drive" OFF)

include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)
project(difnif_usb C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(difnif_usb main.c drives.c loader.c ghostfat.c usb_descriptors.c)
target_include_directories(difnif_usb PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_compile_options(difnif_usb PRIVATE -Wall -Wextra)
# A bare crystal on our own board can be slower to start than the Pico's
target_compile_definitions(difnif_usb PRIVATE PICO_XOSC_STARTUP_DELAY_MULTIPLIER=64)
target_link_libraries(difnif_usb pico_stdlib pico_unique_id pico_bootrom
                      hardware_spi hardware_uart hardware_irq
                      tinyusb_device tinyusb_board)
if(REV_P3)
    target_sources(difnif_usb PRIVATE share.c sdcard.c sdio.c)
    pico_generate_pio_header(difnif_usb ${CMAKE_CURRENT_LIST_DIR}/sdio.pio)
    target_compile_definitions(difnif_usb PRIVATE DIFNIF_P3=1)
    target_link_libraries(difnif_usb hardware_pio hardware_dma hardware_adc)
endif()
pico_enable_stdio_usb(difnif_usb 0)
pico_enable_stdio_uart(difnif_usb 0)
pico_set_program_name(difnif_usb "DifNif USB")
pico_add_extra_outputs(difnif_usb)
