#!/bin/bash
# Runs the USB chip's own firmware (built for Rev P3) in a simulation of the
# board. Needs "make BOARD=p3" first (for the assembled PIO programs and the
# SDK's TinyUSB), Icarus Verilog, and a C compiler.
#
#   sim.sh build            the simulated chip: build/sim/chip.vpi
#   sim.sh card [VVP ARGS]  with an SD card only (card_t.v): its three parts at
#                           the same time, about a minute
#   sim.sh timing           those with the slowest and quickest parts, 2 minutes
#   sim.sh system [CYCLE WORST SEED [VVP ARGS]]   with the FPGA design, its
#                           firmware, the card and a PS/2 (difnif72_t.v)
#
# VVP arguments: +usblog shows the serial port, +slow is a slow and uneven
# processor, +seed=N, +noreassert: a waiting state machine doesn't keep
# driving its side-set pin (the datasheet doesn't say).
#
# Copyright (c) 2026 thenetworkinglab
# SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
set -e
cd "$(dirname "$0")/.."
B=build/sim
V=../verilog
export PATH="$PATH:/opt/oss-cad-suite/bin"

build() {
    local inc iv tu=$PICO_SDK_PATH/lib/tinyusb/src
    mkdir -p $B/sdk
    for h in hardware/{adc,clocks,dma,gpio,irq,pio,spi,sync,timer,uart} pico/{bootrom,stdlib,unique_id} bsp/board_api; do
        mkdir -p $B/sdk/$(dirname $h)
        echo '#include "sdk_sim.h"' > $B/sdk/$h.h
    done
    iv=$(dirname "$(command -v iverilog)")/../include/iverilog
    inc="-I$B/sdk -Isim -I. -Ibuild/p3 -isystem $tu -isystem $iv"
    local def="-DDIFNIF_P3=1 -DSHARE_SPEEDUP=200 -DCFG_TUSB_MCU=OPT_MCU_NONE -DCFG_TUSB_OS=OPT_OS_NONE -DTUP_DCD_ENDPOINT_MAX=16"
    local flags="-std=gnu11 -O1 -g -fPIC $inc $def"
    rm -f $B/*.o
    for f in main drives share sdcard sdio loader ghostfat usb_descriptors; do
        cc $flags -Wall -Wextra -Dmain=firmware_main -c -o $B/$f.o $f.c &
    done
    for f in chip host; do cc $flags -Wall -Wextra -c -o $B/$f.o sim/$f.c & done
    for f in tusb device/usbd device/usbd_control class/msc/msc_device class/cdc/cdc_device common/tusb_fifo; do
        cc $flags -w -c -o $B/tu_$(basename $f).o $tu/$f.c &
    done
    wait
    if [ "$(uname)" = Darwin ]; then
        cc -bundle -undefined dynamic_lookup -o $B/chip.vpi $B/*.o
    else
        cc -shared -o $B/chip.vpi $B/*.o -lpthread
    fi
    # Nothing left over but the simulator's own functions
    # (and TinyUSB's optional callbacks)
    if nm -u $B/chip.vpi | grep -E '_(tud|usbd|dcd|gpio|pio|dma|hw|sd|sdio)_' | grep -vE '_cb$|dcd_edpt_xfer_fifo$'; then
        echo "the simulated chip didn't build"; exit 1
    fi
}

one_card() {    # NAME IVERILOG-ARGS -- VVP-ARGS; the output goes to NAME.log
    local name=$1 p=(); shift
    while [ $# -gt 0 ] && [ "$1" != -- ]; do p+=("$1"); shift; done
    [ $# -gt 0 ] && shift
    iverilog -g2012 -o $B/$name.vvp -s card_t "${p[@]}" sim/card_t.v sim/usbchip.v $V/sdcard_model.v
    vvp -n -M$B -mchip $B/$name.vvp "$@" > $B/$name.log 2>&1
}

# The same with the slowest and quickest cards, pads and processor; one
# after another, each three parts at once
timing() {
    local n=0 t ok=1
    # card's delay, its hold, pads, clock phase (ns), then VVP arguments
    for t in "14 0 6 0 +slow" "14 13 1 2 +slow +noreassert" "1 0.5 1 1 +seed=7" "8 7 4 3 +slow +seed=9"; do
        set -- $t
        for part in 1 2 3; do
            one_card t$n-$part -Pcard_t.PART=$part -Pcard_t.ODLY=$1 -Pcard_t.TOH=$2 \
                -Pcard_t.PIN_DLY=$3 -Pcard_t.PHASE=$4 -- "${@:5}" &
        done
        wait
        echo "card $1 ns (holds $2), pads $3 ns, $4, ${*:5}"
        grep -hE '^(FAIL|RESULT)' $B/t$n-[123].log
        n=$((n + 1))
    done
}

card() {
    for part in 1 2 3; do one_card card$part -Pcard_t.PART=$part -- "$@" & done
    wait
    cat $B/card[123].log
}

system() {
    local cycle=${1:-250} worst=${2:-0} seed=${3:-1}; shift $(($# < 3 ? $# : 3))
    local w=$PWD/$B/system-$cycle-$worst-$seed
    mkdir -p $w
    make -s -C ../fw
    cp $V/fw.hex $w/
    local defs cells
    defs=$(python3 $V/mksdimg.py $w/sdimg.hex)
    cells=$(dirname "$(command -v yosys)")/../share/yosys/ice40/cells_sim.v
    iverilog -g2012 -I$V -DMCA_USE_POS -DDIFNIF_CPU -DDIFNIF_P3 -DUSBCHIP $defs \
        -DSDIMG="\"sdimg.hex\"" -o $w/sim.vvp -s difnif72_t \
        -Pdifnif72_t.CYCLE=$cycle -Pdifnif72_t.WORST=$worst -Pdifnif72_t.BOARD=3 -Pdifnif72_t.SEED=$seed \
        $V/{difnif72_t,difnif_top,mcabus,teensy,sectorbuf,soc,picorv32,sdhost,sdbridge,sdcard_model}.v \
        $cells sim/usbchip.v
    for part in 1 2 3; do
        (cd $w && vvp -n -M.. -mchip sim.vvp +seed=$seed +part=$part "$@" > log$part 2>&1) &
    done
    wait
    grep -hE '^(FAIL|RESULT)|TIMEOUT' $w/log[123]
}

case ${1:-} in
build) build ;;
card) shift; card "$@" ;;
timing) timing ;;
system) shift; system "$@" ;;
*) sed -n '2,/^set/p' "$0" | grep '^#'; exit 1 ;;
esac
