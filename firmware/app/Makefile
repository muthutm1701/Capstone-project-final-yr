# Application build. One binary per slot, because the code is linked to an
# absolute address (handoff 6.1).
#   make SLOT=A                 -> build/slotA/app_slotA.bin
#   make SLOT=B BUGGY=1         -> build/slotB_buggy/app_slotB.bin  (never confirms)
#   make SLOT=A PAD_KB=32       -> bigger image for the update-time experiment

SLOT   ?= A
BUGGY  ?= 0
PAD_KB ?= 0

ifeq ($(SLOT),A)
  SLOT_ID  := 0
  VTOR_OFF := 0x00020200U
else ifeq ($(SLOT),B)
  SLOT_ID  := 1
  VTOR_OFF := 0x00040200U
else
  $(error SLOT must be A or B)
endif

TARGET   := app_slot$(SLOT)
BUILD    := build/slot$(SLOT)$(if $(filter 1,$(BUGGY)),_buggy)$(if $(filter-out 0,$(PAD_KB)),_pad$(PAD_KB)k)
LDSCRIPT := $(abspath ../common/ld/app_slot$(SLOT).ld)

FRT      := $(abspath ../../third_party/freertos)
SRC      := $(abspath main.c) \
            $(FRT)/tasks.c $(FRT)/queue.c $(FRT)/list.c $(FRT)/timers.c \
            $(FRT)/portable/GCC/ARM_CM4F/port.c $(FRT)/portable/MemMang/heap_4.c
INC      := -I$(abspath .) -I$(FRT)/include -I$(FRT)/portable/GCC/ARM_CM4F
EXTRA_HDRS := $(abspath FreeRTOSConfig.h)

# USER_VECT_TAB_ADDRESS + VECT_TAB_OFFSET make SystemInit() point VTOR at this
# slot's vector table (system_stm32f4xx.c). The bootloader already does this
# before jumping; this keeps the app correct when started from a debugger too.
DEFS     := -DAPP_SLOT=$(SLOT_ID) -DAPP_BUGGY=$(BUGGY) -DAPP_PAD_KB=$(PAD_KB) \
            -DUSER_VECT_TAB_ADDRESS -DVECT_TAB_OFFSET=$(VTOR_OFF) -DBOARD_SYSCLK_MHZ=180

include ../common/common.mk
