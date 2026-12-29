# libfp882 -- MC68882 peripheral library for the CMMC-68 (GNU make)
#
#   make                         build/libfp882.a with m68k-elf-gcc
#   make CROSS=<prefix>          another toolchain, e.g. the NetBSD one:
#                                CROSS=<tooldir>/bin/m68010--netbsdelf-
#   make BUILD=<dir>             object directory (default: build)
#   make FP882_BASE=0x...        CIR base address (default: fp882reg.h:
#                                0xFD6000, 0xFFF000 for NetBSD programs)
#   make OMIT="sqrt sqrtf"       leave functions out of the archive
#   make clean
#
# See README.md for how to link it.

CROSS      ?= m68k-elf-
CC          = $(CROSS)gcc
AR          = $(CROSS)ar
CPUFLAGS   ?= -m68010
OPTFLAGS   ?= -O2 -fomit-frame-pointer
FP882_BASE ?=
BUILD      ?= build
OMIT       ?=

DEFS    = $(if $(FP882_BASE),-DFP882_BASE=$(FP882_BASE))
CFLAGS  = $(CPUFLAGS) $(OPTFLAGS) -Wall -Wextra -ffreestanding -fno-pic $(DEFS) -I.
SFLAGS  = $(CPUFLAGS) $(DEFS) -I.

LIB = $(BUILD)/libfp882.a

# name:operation.  Each becomes one object, so a program only gets the
# routines it calls.
ARITH    = add:ADD sub:SUB mul:MUL div:DIV
DYADIC   = fmod:MOD remainder:REM
MONADIC  = sqrt:SQRT sin:SIN cos:COS tan:TAN asin:ASIN acos:ACOS atan:ATAN \
           sinh:SINH cosh:COSH tanh:TANH atanh:ATANH \
           exp:ETOX expm1:ETOXM1 exp2:TWOTOX \
           log:LOGN log10:LOG10 log2:LOG2 log1p:LOGNP1 \
           rint:INT trunc:INTRZ

OBJS =
name = $(word 1,$(subst :, ,$(1)))
op   = $(word 2,$(subst :, ,$(1)))

# $(call gen,function,template,operation,extra flags)
define gen
ifeq ($$(filter $(1),$$(OMIT)),)
OBJS += $$(BUILD)/$(1).o
$$(BUILD)/$(1).o: $(2).S fp882asm.h fp882reg.h Makefile | $$(BUILD)
	$$(CC) $$(SFLAGS) -DNAME=$(1) -DOP=FP882_OP_$(3) $(4) -c -o $$@ $$<
endif
endef

$(foreach p,$(ARITH),$(eval $(call gen,__$(call name,$(p))df3,dyadic,$(call op,$(p)),-DDOUBLE)))
$(foreach p,$(ARITH),$(eval $(call gen,__$(call name,$(p))sf3,dyadic,$(call op,$(p)),)))
$(foreach p,$(DYADIC),$(eval $(call gen,$(call name,$(p)),dyadic,$(call op,$(p)),-DDOUBLE)))
$(foreach p,$(DYADIC),$(eval $(call gen,$(call name,$(p))f,dyadic,$(call op,$(p)),)))
$(foreach p,$(MONADIC),$(eval $(call gen,$(call name,$(p)),monadic,$(call op,$(p)),-DDOUBLE)))
$(foreach p,$(MONADIC),$(eval $(call gen,$(call name,$(p))f,monadic,$(call op,$(p)),)))

OBJS += $(BUILD)/neg.o $(BUILD)/ctl.o $(BUILD)/dot.o \
        $(BUILD)/cmpdf.o $(BUILD)/cmpsf.o

all: $(LIB)

$(LIB): $(OBJS)
	$(AR) rcs $@.tmp $(OBJS)
	mv -f $@.tmp $@

$(BUILD)/%.o: %.S fp882asm.h fp882reg.h Makefile | $(BUILD)
	$(CC) $(SFLAGS) -c -o $@ $<

$(BUILD)/%.o: %.c Makefile | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD):
	mkdir -p $@

clean:
	rm -f $(OBJS) $(LIB)

.DEFAULT_GOAL := all
.PHONY: all clean
