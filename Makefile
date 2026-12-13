IDF_PATH ?= /home/rudra/esp/esp-idf-v6.0.1
PORT     ?= /dev/ttyACM0

.PHONY: all fpga fpga-sim test-sump firmware flash clean

all: fpga-sim fpga test-sump firmware

fpga-sim:
	mkdir -p fpga/build
	iverilog -g2012 -o fpga/build/sim.vvp tools/forgefpga-flow/sim/slg_cells.v fpga/src/shrike_la_top.v fpga/tb/tb_shrike_la.v
	vvp fpga/build/sim.vvp

fpga:
	./scripts/build_fpga.sh

test-sump:
	gcc -Wall -Wextra -Werror -O2 tests/test_sump.c firmware/main/sump.c -o tests/test_sump
	./tests/test_sump

firmware: fpga
	bash -c 'source "$(IDF_PATH)/export.sh" >/dev/null 2>&1 && cd firmware && idf.py build'

flash: firmware
	bash -c 'source "$(IDF_PATH)/export.sh" >/dev/null 2>&1 && cd firmware && idf.py -p "$(PORT)" flash'

clean:
	rm -rf fpga/build firmware/build tests/test_sump
