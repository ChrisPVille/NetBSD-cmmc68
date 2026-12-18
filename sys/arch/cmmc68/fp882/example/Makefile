# libfp882 bare-metal example -- built like the examples in the CMMC-68
# hardware repository, whose common files it uses.
#
#   make                       needs m68k-elf-gcc and the hardware repo
#   make CMMC68=/path/to/cmmc-68
#   make CROSS=<prefix> LIBGCC=/path/to/libgcc.a     another toolchain
#
# Output: fp882_example.bin (4 KB bootloader + payload, loads at PA
# 0x400000) and fp882_example.srec.  Run it in the simulator with
#   <cmmc-68>/emu/cmmc-68/build/sim -boot fp882_example.bin

.DEFAULT_GOAL := all

CMMC68 ?= $(HOME)/git/cmmc-68
COMMON  = $(CMMC68)/examples/common
FP882   = ..
CROSS  ?= m68k-elf-
LIBGCC ?= -lgcc

PROG = fp882_example
OBJS = crt0.o main.o selftest.o

# Bare metal: no newlib, no startup files.  libfp882 goes ahead of
# libgcc so its arithmetic replaces libgcc's soft-float routines.
CFLAGS  = -ffreestanding -nostdlib -fno-builtin -fno-common -I$(FP882)
EXTRA_LDFLAGS = -nostartfiles -nostdlib -Wl,-Map,$(PROG).map
EXTRA_LDLIBS  = $(FP882)/build/libfp882.a $(LIBGCC)

include $(COMMON)/Makefile.inc

# Makefile.inc names the m68k-elf tools; CROSS selects others.
CC      = $(CROSS)gcc
AS      = $(CROSS)as
LD_BIN  = $(CROSS)ld
OBJCOPY = $(CROSS)objcopy
OBJDUMP = $(CROSS)objdump

$(PROG).elf: $(FP882)/build/libfp882.a

$(FP882)/build/libfp882.a: FORCE
	$(MAKE) -C $(FP882) CROSS=$(CROSS)

main.o: main.c $(COMMON)/cmmc68.h $(FP882)/fp882.h
	$(CC) $(CFLAGS) -c $< -o $@

selftest.o: $(FP882)/test/selftest.c $(FP882)/fp882.h
	$(CC) $(CFLAGS) -c $< -o $@

FORCE:
.PHONY: FORCE
