# Kojot switch firmware, one source tree for two boards:
#
#   make BOARD=f29   Innbox F29: MCF52258 (ColdFire V2) + 2x AR8328  (default)
#   make BOARD=f28   Innbox F28: MCF51CN128 (ColdFire V1) + 2x AR8328
#   make all-boards  both
#
# Shared code is in src/, the chip layer (startup, clock, timer, UART,
# GPIO, flash, linker scripts) in src/chip/<chip>/, and the board facts
# (pins, flash layout, RAM budget) in src/board/<board>.h.
# Output goes to build/<board>/.
#
# Works with a bare-metal m68k-elf- toolchain or Ubuntu/Debian's
# m68k-linux-gnu- cross compiler (no libc or libgcc is linked).

BOARD ?= f29

ifeq ($(BOARD),f29)
CHIP     = mcf52258
CPU      = -mcpu=52259
else ifeq ($(BOARD),f28)
CHIP     = mcf51cn
CPU      = -mcpu=51cn
else
$(error unknown BOARD '$(BOARD)': use f29 or f28)
endif

CROSS ?= $(shell command -v m68k-elf-gcc >/dev/null 2>&1 && echo m68k-elf- || echo m68k-linux-gnu-)
CC      = $(CROSS)gcc
OBJCOPY = $(CROSS)objcopy
OBJDUMP = $(CROSS)objdump
SIZE    = $(CROSS)size
PYTHON ?= python3

CHIPDIR = src/chip/$(CHIP)
B       = build/$(BOARD)
P       = $(B)/kojot-$(BOARD)

CFLAGS  = $(CPU) -Os -g -std=c99 -Wall -Wextra -Wno-unused-parameter \
          -ffreestanding -fno-builtin -fno-common -fno-pic -fno-pie \
          -fno-stack-protector -ffunction-sections -fdata-sections \
          -fno-delete-null-pointer-checks \
          -DBOARD_$(shell echo $(BOARD) | tr a-z A-Z) -Isrc -I$(CHIPDIR)
LDFLAGS = -nostdlib -nostartfiles -static -no-pie -Wl,--gc-sections -Wl,--build-id=none \
          -Wl,--no-warn-rwx-segments -Wl,-z,noexecstack

CHIP_SRCS = $(CHIPDIR)/start.S $(CHIPDIR)/sys.c $(CHIPDIR)/uart.c $(CHIPDIR)/gpio.c \
            $(CHIPDIR)/flash.c $(wildcard $(CHIPDIR)/libgcc.c)
SRCS = $(CHIP_SRCS) src/console.c src/fmt.c src/mdio.c src/ar8328.c \
       src/config.c src/bootsel.c src/fwupdate.c src/switch.c src/sfp.c src/fec.c src/net.c \
       src/tcp.c src/tftp.c src/http.c src/cfgtext.c src/web_data.c src/main.c
BOOT_SRCS = $(CHIPDIR)/boot.S boot/boot.c src/bootsel.c $(wildcard $(CHIPDIR)/libgcc.c)
HDRS = $(wildcard src/*.h src/board/*.h $(CHIPDIR)/*.h)

SLOT_A = $(shell sed -n 's/^\#define SLOT_A_BASE *\(0x[0-9a-fA-F]*\)u.*/\1/p' src/board/$(BOARD).h)
SLOT_B = $(shell sed -n 's/^\#define SLOT_B_BASE *\(0x[0-9a-fA-F]*\)u.*/\1/p' src/board/$(BOARD).h)

FW_VERSION := $(shell sed -n 's/^\#define FW_VERSION_STR "\([0-9.]*\)"$$/\1/p' src/sys.h)

# <P>-flash.bin   bootloader + firmware in slot A: first install over BDM
#                 (add the unit's MAC with tools/put-unit-data.py first)
# <P>-update.kfw  firmware for both slots: update through the web UI
# <P>-test-noconfirm.kfw  fallback test (never confirms itself)
# <P>-ram.bin     (F29 only) test image for SRAM, flash untouched
# <P>-<version>.img  stock-format TFTP upgrade file:
#                 installs Kojot over the network on a unit that still runs
#                 the stock firmware (F28: through SNMP, see docs/network-install.md)
INSTALL_IMG = $(P)-$(FW_VERSION).img
TARGETS = $(P)-flash.bin $(P)-update.kfw $(P)-test-noconfirm.kfw $(INSTALL_IMG)
ifeq ($(BOARD),f29)
TARGETS += $(P)-ram.bin
INST_SRCS = inst/inst.S inst/inst.c
else
INST_SRCS = inst/inst-f28.S inst/inst-f28.c
endif

all: $(TARGETS)

all-boards:
	$(MAKE) BOARD=f29
	$(MAKE) BOARD=f28

# Re-pack the web page when it changes (needs Python 3, standard library only).
src/web_data.c: web/index.html tools/mkweb.py
	$(PYTHON) tools/mkweb.py web/index.html $@

$(P)-boot.elf: $(BOOT_SRCS) $(HDRS) $(CHIPDIR)/boot.ld | $(B)
	$(CC) $(CFLAGS) $(LDFLAGS) -T $(CHIPDIR)/boot.ld -Wl,-Map=$(@:.elf=.map) -o $@ $(BOOT_SRCS)
	$(SIZE) $@

$(P)-a.elf: $(SRCS) $(HDRS) $(CHIPDIR)/slot.ld | $(B)
	$(CC) $(CFLAGS) -DSLOT_BUILD -DSLOT_BASE=$(SLOT_A)u $(LDFLAGS) -Wl,--defsym=SLOT_BASE=$(SLOT_A) \
	    -T $(CHIPDIR)/slot.ld -Wl,-Map=$(@:.elf=.map) -o $@ $(SRCS)
	$(SIZE) $@

$(P)-b.elf: $(SRCS) $(HDRS) $(CHIPDIR)/slot.ld | $(B)
	$(CC) $(CFLAGS) -DSLOT_BUILD -DSLOT_BASE=$(SLOT_B)u $(LDFLAGS) -Wl,--defsym=SLOT_BASE=$(SLOT_B) \
	    -T $(CHIPDIR)/slot.ld -Wl,-Map=$(@:.elf=.map) -o $@ $(SRCS)

# Fallback test: firmware that never confirms itself and restarts after
# 60 s; after 3 tries the bootloader must go back to the previous firmware.
$(P)-t%.elf: $(SRCS) $(HDRS) $(CHIPDIR)/slot.ld | $(B)
	$(CC) $(CFLAGS) -DFW_TEST_NOCONFIRM -DSLOT_BUILD -DSLOT_BASE=$(if $(filter a,$*),$(SLOT_A),$(SLOT_B))u $(LDFLAGS) \
	    -Wl,--defsym=SLOT_BASE=$(if $(filter a,$*),$(SLOT_A),$(SLOT_B)) -T $(CHIPDIR)/slot.ld -o $@ $(SRCS)

$(P)-test-noconfirm.kfw: $(P)-boot.bin $(P)-ta.bin $(P)-tb.bin tools/mkkfw.py
	$(PYTHON) tools/mkkfw.py --board $(BOARD) $(P)-boot.bin $(P)-ta.bin $(P)-tb.bin $(P)-test-flash.tmp $@
	rm -f $(P)-test-flash.tmp

$(P)-flash.bin $(P)-update.kfw &: $(P)-boot.bin $(P)-a.bin $(P)-b.bin tools/mkkfw.py
	$(PYTHON) tools/mkkfw.py --board $(BOARD) $(P)-boot.bin $(P)-a.bin $(P)-b.bin \
	    $(P)-flash.bin $(P)-update.kfw

# ---- network installer (stock-format TFTP upgrade image)
$(P)-inst.elf: $(INST_SRCS) src/bootsel.c $(HDRS) $(CHIPDIR)/inst.ld | $(B)
	$(CC) $(CFLAGS) $(LDFLAGS) -T $(CHIPDIR)/inst.ld -Wl,-Map=$(@:.elf=.map) -o $@ $(INST_SRCS) src/bootsel.c \
	    $(wildcard $(CHIPDIR)/libgcc.c)
	$(SIZE) $@

ifeq ($(BOARD),f29)
$(INSTALL_IMG): $(P)-inst.bin $(P)-flash.bin tools/mkstockimg.py
	$(PYTHON) tools/mkstockimg.py $(P)-inst.bin $(P)-flash.bin $(FW_VERSION) $@
else
$(INSTALL_IMG): $(P)-inst.bin $(P)-boot.bin $(P)-b.bin tools/mkstockimg.py
	$(PYTHON) tools/mkstockimg.py --board f28 $(P)-inst.bin $(P)-boot.bin $(P)-b.bin $(FW_VERSION) $@
endif

$(P)-ram.elf: $(SRCS) $(HDRS) $(CHIPDIR)/ram.ld | $(B)
	$(CC) $(CFLAGS) -DRAM_BUILD $(LDFLAGS) -T $(CHIPDIR)/ram.ld -Wl,-Map=$(@:.elf=.map) -o $@ $(SRCS)
	$(SIZE) $@

$(B)/%.bin: $(B)/%.elf
	$(OBJCOPY) -O binary --gap-fill 0xff $< $@
	$(OBJDUMP) -d $< > $(@:.bin=.lst)
	@ls -l $@

$(B):
	mkdir -p $(B)

clean:
	rm -rf build

.PHONY: all all-boards clean
