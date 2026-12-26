# Top-level firmware build: bootloader + every app variant + signed images.
#
#   make PREFIX=/path/to/bin/arm-none-eabi-      (or have arm-none-eabi-gcc on PATH)
#
# Output in images/:
#   bootloader.bin            flash at 0x08000000
#   app_v1_A.img              factory image, flash at 0x08020000
#   app_v2_{A,B}.img          good update          (T2)
#   app_v3_{A,B}_buggy.img    never confirms       (T8 rollback demo)
#   app_v4_{A,B}.img          good update after the rollback
#   app_v{10,11}_{A,B}_pad*.img  bigger images for the update-time experiment (E6)
# Unsigned app binaries stay in app/build/ for powercut_hw.py, which signs a
# fresh higher version for every trial.

ROOT   := ..
PYTHON ?= $(firstword $(wildcard $(ROOT)/.venv/Scripts/python.exe $(ROOT)/.venv/bin/python) python3)
SIGN   := $(PYTHON) $(ROOT)/tools/sign.py
IMG    := images
APPB   := app/build

.PHONY: all bootloader apps images clean

all: images

bootloader:
	$(MAKE) -C bootloader

apps:
	$(MAKE) -C app SLOT=A
	$(MAKE) -C app SLOT=B
	$(MAKE) -C app SLOT=A BUGGY=1
	$(MAKE) -C app SLOT=B BUGGY=1
	$(MAKE) -C app SLOT=A PAD_KB=32
	$(MAKE) -C app SLOT=B PAD_KB=32
	$(MAKE) -C app SLOT=A PAD_KB=90
	$(MAKE) -C app SLOT=B PAD_KB=90

images: bootloader apps
	@mkdir -p $(IMG)
	cp bootloader/build/bootloader.bin $(IMG)/
	$(SIGN) --bin $(APPB)/slotA/app_slotA.bin --version 1 --slot A --out $(IMG)/app_v1_A.img
	$(SIGN) --bin $(APPB)/slotA/app_slotA.bin --version 2 --slot A --out $(IMG)/app_v2_A.img
	$(SIGN) --bin $(APPB)/slotB/app_slotB.bin --version 2 --slot B --out $(IMG)/app_v2_B.img
	$(SIGN) --bin $(APPB)/slotA_buggy/app_slotA.bin --version 3 --slot A --out $(IMG)/app_v3_A_buggy.img
	$(SIGN) --bin $(APPB)/slotB_buggy/app_slotB.bin --version 3 --slot B --out $(IMG)/app_v3_B_buggy.img
	$(SIGN) --bin $(APPB)/slotA/app_slotA.bin --version 4 --slot A --out $(IMG)/app_v4_A.img
	$(SIGN) --bin $(APPB)/slotB/app_slotB.bin --version 4 --slot B --out $(IMG)/app_v4_B.img
	$(SIGN) --bin $(APPB)/slotA_pad32k/app_slotA.bin --version 10 --slot A --out $(IMG)/app_v10_A_pad32k.img
	$(SIGN) --bin $(APPB)/slotB_pad32k/app_slotB.bin --version 10 --slot B --out $(IMG)/app_v10_B_pad32k.img
	$(SIGN) --bin $(APPB)/slotA_pad90k/app_slotA.bin --version 11 --slot A --out $(IMG)/app_v11_A_pad90k.img
	$(SIGN) --bin $(APPB)/slotB_pad90k/app_slotB.bin --version 11 --slot B --out $(IMG)/app_v11_B_pad90k.img

clean:
	$(MAKE) -C bootloader clean
	rm -rf app/build $(IMG)
