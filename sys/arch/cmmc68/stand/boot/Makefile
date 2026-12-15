CROSS?=	m68k-elf
CC=	${CROSS}-gcc
LD=	${CROSS}-ld
OBJCOPY=${CROSS}-objcopy
LDEMUL?=m68kelf	# m68kelfnbsd with the NetBSD cross toolchain

# boot.S is run through cpp so it can share ../../include/cmmc68_mem.h
# with the kernel and the MRAM image builder.

boot.bin: boot.o boot.ld
	${LD} -m ${LDEMUL} -T boot.ld -o boot.elf boot.o
	${OBJCOPY} -O binary boot.elf boot.bin

boot.o: boot.S ../../include/cmmc68_mem.h
	${CC} -m68010 -nostdinc -x assembler-with-cpp -Wa,-g -c -o boot.o boot.S

clean:
	rm -f boot.o boot.elf boot.bin
