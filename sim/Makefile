# PC simulation build (Linux / WSL / Git Bash on Windows with MinGW gcc).
#
#   make test               unit + system tests (T1..T10 + extras)
#   make powercut N=1000    power-cut experiments -> ../results/*.csv
#   make plots              graphs from the CSVs -> ../results/*.png
#   make interop            Python sign.py  ->  C/Monocypher verifier
#   make e2e                tools/flash_tool.py  ->  simulated device (pipes)
#   make clean

ifeq ($(origin CC),default)
  CC := gcc
endif
ROOT    := ..
BUILD   := build
N       ?= 1000
SEED    ?= 20261226

CFLAGS  ?= -std=gnu11 -O2 -g
CFLAGS  += -Wall -Wextra -Wno-unused-parameter
INC     := -I$(ROOT)/core -I$(ROOT)/port -I$(ROOT)/port/sim \
           -I$(ROOT)/third_party/monocypher -I$(ROOT)/third_party/monocypher/optional -I.

ifeq ($(OS),Windows_NT)
  EXE := .exe
else
  EXE :=
endif

# Prefer the project virtualenv if it exists.
PYTHON ?= $(firstword $(wildcard $(ROOT)/.venv/Scripts/python.exe $(ROOT)/.venv/bin/python) python3)

CORE_SRC := $(wildcard $(ROOT)/core/*.c)
LIB_SRC  := $(CORE_SRC) $(ROOT)/port/sim/port_sim.c simlib.c \
            $(ROOT)/third_party/monocypher/monocypher.c \
            $(ROOT)/third_party/monocypher/optional/monocypher-ed25519.c
LIB_OBJ  := $(patsubst %.c,$(BUILD)/obj/%.o,$(notdir $(LIB_SRC)))
HDRS     := $(wildcard $(ROOT)/core/*.h $(ROOT)/port/*.h $(ROOT)/port/sim/*.h *.h)

vpath %.c $(ROOT)/core $(ROOT)/port/sim . $(ROOT)/third_party/monocypher $(ROOT)/third_party/monocypher/optional

PROGS := $(BUILD)/tests$(EXE) $(BUILD)/powercut$(EXE) $(BUILD)/sim_device$(EXE) $(BUILD)/sim_tool$(EXE)

.PHONY: all test powercut plots interop e2e clean

all: $(PROGS)

$(BUILD)/obj/%.o: %.c $(HDRS)
	@mkdir -p $(BUILD)/obj
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

$(BUILD)/%$(EXE): $(BUILD)/obj/%.o $(LIB_OBJ)
	$(CC) $(CFLAGS) -o $@ $^

test: $(BUILD)/tests$(EXE)
	$(BUILD)/tests$(EXE)

RESULTS := $(ROOT)/results

powercut: $(BUILD)/powercut$(EXE)
	@mkdir -p $(RESULTS)
	$(BUILD)/powercut$(EXE) --mode sweep  --scenario good  --seed $(SEED) --out $(RESULTS)/sim_sweep_good.csv
	$(BUILD)/powercut$(EXE) --mode random --scenario good  --n $(N) --seed $(SEED) --out $(RESULTS)/sim_random_good.csv
	$(BUILD)/powercut$(EXE) --mode random --scenario good  --n $(N) --seed $(SEED) --erase-model random --out $(RESULTS)/sim_random_good_erasernd.csv
	$(BUILD)/powercut$(EXE) --mode stratified --scenario good --n $(N) --seed $(SEED) --out $(RESULTS)/sim_strat_good.csv
	$(BUILD)/powercut$(EXE) --mode stratified --scenario buggy --n $(N) --seed $(SEED) --out $(RESULTS)/sim_strat_buggy.csv
	$(BUILD)/powercut$(EXE) --mode stratified --scenario good --n $(N) --seed $(SEED) --double --out $(RESULTS)/sim_strat_good_double.csv

plots:
	$(PYTHON) $(ROOT)/tools/plot_results.py --results $(RESULTS)

interop: $(BUILD)/sim_tool$(EXE)
	$(PYTHON) interop_test.py --sim-tool $(BUILD)/sim_tool$(EXE) --work $(BUILD)/interop

e2e: $(BUILD)/sim_device$(EXE)
	$(PYTHON) e2e_test.py --sim-device $(BUILD)/sim_device$(EXE) --work $(BUILD)/e2e

clean:
	rm -rf $(BUILD)
