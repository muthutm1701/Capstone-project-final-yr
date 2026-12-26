# common.mk - shared GCC build rules for the bootloader and the app.
#
# Toolchain: arm-none-eabi-gcc on PATH, or pass PREFIX=/path/to/bin/arm-none-eabi-
# (STM32CubeIDE ships one under plugins/...gnu-tools-for-stm32.../tools/bin).

ROOT     := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
FWC      := $(ROOT)/firmware/common
TP       := $(ROOT)/third_party

PREFIX   ?= arm-none-eabi-
CC       := $(PREFIX)gcc
OBJCOPY  := $(PREFIX)objcopy
SIZE     := $(PREFIX)size

CPU      := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard
DEFS     += -DSTM32F446xx -DUSE_HAL_DRIVER
OPT      ?= -Os

INC      += -I$(FWC) -I$(ROOT)/core -I$(ROOT)/port -I$(ROOT)/port/stm32 \
            -I$(TP)/cmsis/Include -I$(TP)/cmsis_device_f4/Include -I$(TP)/stm32f4xx_hal/Inc \
            -I$(TP)/monocypher -I$(TP)/monocypher/optional

CFLAGS   := $(CPU) $(DEFS) $(OPT) -g3 -std=gnu11 -ffunction-sections -fdata-sections -fno-common
WARN_OWN := -Wall -Wextra -Wno-unused-parameter
WARN_TP  := -w                      # vendor code is compiled as-is

LDFLAGS  := $(CPU) -T$(LDSCRIPT) -L$(FWC)/ld -Wl,--gc-sections -Wl,-Map=$(BUILD)/$(TARGET).map \
            -Wl,--print-memory-usage -Wl,--no-warn-rwx-segments --specs=nano.specs --specs=nosys.specs

HAL_MODS := hal hal_cortex hal_rcc hal_rcc_ex hal_gpio hal_uart hal_dma hal_dma_ex \
            hal_flash hal_flash_ex hal_flash_ramfunc hal_pwr hal_pwr_ex hal_iwdg hal_exti
HAL_SRC  := $(patsubst %,$(TP)/stm32f4xx_hal/Src/stm32f4xx_%.c,$(HAL_MODS))
DEV_SRC  := $(TP)/cmsis_device_f4/Source/Templates/system_stm32f4xx.c \
            $(TP)/cmsis_device_f4/Source/Templates/gcc/startup_stm32f446xx.s
CORE_SRC := $(wildcard $(ROOT)/core/*.c)
CRYPTO_SRC := $(TP)/monocypher/monocypher.c $(TP)/monocypher/optional/monocypher-ed25519.c
PORT_SRC := $(ROOT)/port/stm32/port_stm32.c $(FWC)/board.c $(FWC)/syscalls.c

ALL_SRC  := $(SRC) $(CORE_SRC) $(PORT_SRC) $(CRYPTO_SRC) $(HAL_SRC) $(DEV_SRC)
OBJS     := $(addprefix $(BUILD)/obj/,$(addsuffix .o,$(notdir $(basename $(ALL_SRC)))))
vpath %.c $(sort $(dir $(ALL_SRC)))
vpath %.s $(sort $(dir $(ALL_SRC)))

HDRS     := $(wildcard $(ROOT)/core/*.h $(ROOT)/port/*.h $(ROOT)/port/stm32/*.h $(FWC)/*.h) $(EXTRA_HDRS)

.PHONY: all clean size
all: $(BUILD)/$(TARGET).bin size

$(BUILD)/obj/%.o: %.c $(HDRS)
	@mkdir -p $(BUILD)/obj
	@echo "CC  $(notdir $<)"
	@$(CC) $(CFLAGS) $(if $(findstring third_party,$<),$(WARN_TP),$(WARN_OWN)) $(INC) -c $< -o $@

$(BUILD)/obj/%.o: %.s
	@mkdir -p $(BUILD)/obj
	@echo "AS  $(notdir $<)"
	@$(CC) $(CPU) -x assembler-with-cpp -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJS) $(FWC)/ld/sections.ld $(LDSCRIPT)
	@echo "LD  $@"
	@$(CC) $(LDFLAGS) -o $@ $(OBJS)

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	@$(OBJCOPY) -O binary $< $@

size: $(BUILD)/$(TARGET).elf
	@$(SIZE) $<

clean:
	rm -rf $(BUILD)
