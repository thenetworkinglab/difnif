# DifNif USB chip firmware
#
#   make          builds build/pico/difnif_usb.uf2 (Pico, or Rev P3 itself)
#   make BOARD=pico2_w    for another Pico: build/pico2_w/difnif_usb.uf2
#   make test     runs the loader and the drive on this computer, against a
#                 model of the flash; needs only a C compiler and Python
#
# Building the firmware needs cmake, arm-none-eabi-gcc and the Pico SDK, with
# PICO_SDK_PATH set to where it is.
#
# This file is part of a fork of DifNif; CERN-OHL-S-2.0.

BOARD ?= pico

all:
	cmake -S . -B build/$(BOARD) -DPICO_BOARD=$(BOARD) -DCMAKE_BUILD_TYPE=Release > /dev/null
	$(MAKE) -C build/$(BOARD) difnif_usb
	@ls -l build/$(BOARD)/difnif_usb.uf2

test:
	mkdir -p build
	$(CC) -std=c11 -Wall -Wextra -Werror -g -fsanitize=address,undefined -I. \
	    -o build/test_loader test/test_loader.c loader.c ghostfat.c
	python3 test/test_loader.py

clean:
	rm -rf build

.PHONY: all test clean
