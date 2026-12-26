# -----------------------------------------------------------------------------
# PIC_ETH firmware - stand-alone GNU make build
#
# Needs GNU make and a POSIX shell: Linux, WSL, Git Bash or MSYS2.
#   make            build build/pic_eth.hex (and .elf, .map), print the sizes
#   make clean      remove build/
#   make OPT=-O1    optimisation level (default -O1)
# Windows without a POSIX shell: use build.bat. MPLAB X IDE: open pic_eth.X.
#
# Toolchain: MPLAB XC32 v5.10 + PIC32MZ-EF_DFP 1.5.173 (installed with
# MPLAB X v6.30). Override the paths on the command line if they differ, e.g.
#   make XC32_BIN="/opt/microchip/xc32/v5.10/bin" EXE= DFP="/opt/microchip/mplabx/v6.30/packs/Microchip/PIC32MZ-EF_DFP/1.5.173"
# -----------------------------------------------------------------------------

PROJECT  := pic_eth
DEVICE   := 32MZ2048EFH064
OPT      ?= -O1

# Windows install, reached through /mnt/c when building from WSL
ifneq ($(shell test -x "/mnt/c/Program Files/Microchip/xc32/v5.10/bin/xc32-gcc.exe" && echo y),)
XC32_BIN ?= /mnt/c/Program Files/Microchip/xc32/v5.10/bin
else
XC32_BIN ?= C:/Program Files/Microchip/xc32/v5.10/bin
endif
EXE      ?= .exe
# The Windows compiler needs a Windows-style pack path (forward slashes are fine)
DFP      ?= C:/Program Files/Microchip/MPLABX/v6.30/packs/Microchip/PIC32MZ-EF_DFP/1.5.173

CC       := "$(XC32_BIN)/xc32-gcc$(EXE)"
BIN2HEX  := "$(XC32_BIN)/xc32-bin2hex$(EXE)"
SIZE     := "$(XC32_BIN)/xc32-size$(EXE)"

SRC := \
	src/main.c \
	src/bsp/config_bits.c \
	src/bsp/sysclk.c \
	src/bsp/systick.c \
	src/bsp/board.c \
	src/bsp/hdr_io.c \
	src/bsp/adc.c \
	src/bsp/reset.c \
	src/drivers/i2c5.c \
	src/drivers/eeprom_24aa02e48.c \
	src/drivers/eth_mac.c \
	src/drivers/lan8742a.c \
	src/drivers/usb_cdc.c \
	src/drivers/usb_desc.c \
	src/net/net.c \
	src/net/arp.c \
	src/net/dhcp.c \
	src/net/ipconfig.c \
	src/app/app.c \
	src/app/app_proto.c \
	src/app/app_term.c \
	src/app/app_usb.c \
	src/app/config_store.c \
	src/app/json.c \
	src/app/led_status.c \
	src/app/selftest.c

BUILD    := build
OBJ      := $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SRC))
DEP      := $(OBJ:.o=.d)

CFLAGS   := -mprocessor=$(DEVICE) "-mdfp=$(DFP)" $(OPT) -g \
            -Wall -Wextra -Wno-unused-parameter \
            -ffunction-sections -fdata-sections \
            -Iinclude -MMD -MP
LDFLAGS  := -mprocessor=$(DEVICE) "-mdfp=$(DFP)" \
            -Wl,--gc-sections,-Map=$(BUILD)/$(PROJECT).map,--report-mem

.PHONY: all clean size .build-pre .build-post

all: $(BUILD)/$(PROJECT).hex size

$(BUILD)/obj/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/$(PROJECT).elf: $(OBJ)
	$(CC) $(LDFLAGS) $(OBJ) -o $@

$(BUILD)/$(PROJECT).hex: $(BUILD)/$(PROJECT).elf
	$(BIN2HEX) $<

size: $(BUILD)/$(PROJECT).elf
	$(SIZE) $<

clean:
	rm -rf $(BUILD)

-include $(DEP)
