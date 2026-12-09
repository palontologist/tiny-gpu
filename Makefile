.PHONY: test compile test_graphics

export LIBPYTHON_LOC=$(shell cocotb-config --libpython)
# cocotb 2.x embeds the interpreter itself and refuses to start without this.
export PYGPI_PYTHON_BIN=$(shell cocotb-config --python-bin)
# Test modules are addressed as test.test_x, so the repo root must be importable.
export PYTHONPATH:=$(CURDIR):$(PYTHONPATH)

test_%:
	mkdir -p build
	make compile
	iverilog -o build/sim.vvp -s gpu -g2012 build/gpu.v
	COCOTB_TEST_MODULES=test.test_$* MODULE=test.test_$* vvp -M $$(cocotb-config --lib-dir) -m libcocotbvpi_icarus build/sim.vvp

test_graphics:
	mkdir -p build
	sv2v -w build/rasterizer.v src/rasterizer.sv
	echo '`timescale 1ns/1ns' > build/temp.v
	cat build/rasterizer.v >> build/temp.v
	mv build/temp.v build/rasterizer.v
	iverilog -o build/sim_rasterizer.vvp -s rasterizer -g2012 build/rasterizer.v
	COCOTB_TEST_MODULES=test.test_graphics MODULE=test.test_graphics vvp -M $$(cocotb-config --lib-dir) -m libcocotbvpi_icarus build/sim_rasterizer.vvp

test_graphics_accel_axi:
	mkdir -p build
	sv2v -w build/graphics_accel_axi.v src/rasterizer.sv src/framebuffer_if.sv src/graphics_accel_axi.sv
	echo '`timescale 1ns/1ns' > build/temp.v
	cat build/graphics_accel_axi.v >> build/temp.v
	mv build/temp.v build/graphics_accel_axi.v
	iverilog -o build/sim_graphics_accel_axi.vvp -s graphics_accel_axi -g2012 -Pgraphics_accel_axi.SCREEN_W=64 -Pgraphics_accel_axi.SCREEN_H=64 build/graphics_accel_axi.v
	COCOTB_TEST_MODULES=test.test_graphics_accel_axi MODULE=test.test_graphics_accel_axi vvp -M $$(cocotb-config --lib-dir) -m libcocotbvpi_icarus build/sim_graphics_accel_axi.vvp

test_graphics_shared_fb:
	mkdir -p build
	sv2v -w build/graphics_accel_axi.v src/rasterizer.sv src/framebuffer_if.sv src/graphics_accel_axi.sv
	echo '`timescale 1ns/1ns' > build/temp.v
	cat build/graphics_accel_axi.v >> build/temp.v
	mv build/temp.v build/graphics_accel_axi.v
	iverilog -o build/sim_shared_fb.vvp -s graphics_accel_axi -g2012 -Pgraphics_accel_axi.SCREEN_W=64 -Pgraphics_accel_axi.SCREEN_H=64 build/graphics_accel_axi.v
	COCOTB_TEST_MODULES=test.test_graphics_shared_fb MODULE=test.test_graphics_shared_fb vvp -M $$(cocotb-config --lib-dir) -m libcocotbvpi_icarus build/sim_shared_fb.vvp

compile:
	mkdir -p build
	make compile_alu
	sv2v -I src/* -w build/gpu.v
	echo "" >> build/gpu.v
	cat build/alu.v >> build/gpu.v
	echo '`timescale 1ns/1ns' > build/temp.v
	cat build/gpu.v >> build/temp.v
	mv build/temp.v build/gpu.v

compile_%:
	mkdir -p build
	sv2v -w build/$*.v src/$*.sv

# TODO: Get gtkwave visualization
show_%: %.vcd %.gtkw
	gtkwave $^
