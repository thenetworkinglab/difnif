# DifNif USB chip firmware
#
#   make          builds build/pico/difnif_usb.uf2, for a Pico wired to Rev P2
#   make BOARD=p3         for Rev P3 itself: build/p3/difnif_usb.uf2
#   make BOARD=pico2_w    for another Pico: build/pico2_w/difnif_usb.uf2
#   make test     runs the loader and the drive on this computer, against a
#                 model of the flash; needs only a C compiler and Python
#   make sim      runs the whole Rev P3 firmware against an SD card, in a
#                 Verilog simulation; "make sim-all" adds the timing extremes
#                 and the FPGA design itself (sim/sim.sh; needs Icarus Verilog)
#
# Building the firmware needs cmake, arm-none-eabi-gcc and the Pico SDK, with
# PICO_SDK_PATH set to where it is.
#
# Copyright (c) 2026 thenetworkinglab
# SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later

BOARD ?= pico
ifeq ($(BOARD),p3)
CONFIG = -DPICO_BOARD=pico -DREV_P3=ON
else
CONFIG = -DPICO_BOARD=$(BOARD)
endif

all:
	cmake -S . -B build/$(BOARD) $(CONFIG) -DCMAKE_BUILD_TYPE=Release > /dev/null
	$(MAKE) -C build/$(BOARD) difnif_usb
	@ls -l build/$(BOARD)/difnif_usb.uf2

test:
	mkdir -p build
	$(CC) -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I. \
	    -o build/test_loader test/test_loader.c loader.c ghostfat.c
	python3 test/test_loader.py

sim:
	$(MAKE) BOARD=p3
	sim/sim.sh build
	sim/sim.sh card

sim-all: sim
	sim/sim.sh timing
	sim/sim.sh system 250 0 1

clean:
	rm -rf build

.PHONY: all test sim sim-all clean
