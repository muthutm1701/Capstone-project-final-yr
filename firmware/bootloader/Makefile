# Bootloader: linked at 0x08000000, must fit in 48 KB (sectors S0..S2).
#   make                      build build/bootloader.{elf,bin}
#   make BOARD_SYSCLK_MHZ=16  run at 16 MHz HSI (for verify-time measurements)
#   make PREFIX=/path/to/arm-none-eabi-

TARGET   := bootloader
BOARD_SYSCLK_MHZ ?= 180
BUILD    := build$(if $(filter 16,$(BOARD_SYSCLK_MHZ)),_16mhz)
LDSCRIPT := $(abspath ../common/ld/bootloader.ld)
SRC      := $(abspath main.c)
DEFS     := -DBOARD_SYSCLK_MHZ=$(BOARD_SYSCLK_MHZ)

include ../common/common.mk
