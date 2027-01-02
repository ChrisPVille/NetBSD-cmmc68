# NetBSD/cmmc68 Source Tree

NetBSD source tree with the cmmc68 port: a custom MC68010 board with a
24-bit address bus, 8 MB of non-volatile MRAM, 4 MB of SRAM and a custom
page-table MMU with 128 hardware contexts, a 28-bit physical address
and separate address spaces for the kernel and each process.

Based on NetBSD-current 11.99.11 (upstream trunk `85fb4ec73212`,
2026-12-15), built with the stock GCC 14 / binutils 2.46 toolchain.

The machine is designed to be freestanding. The kernel, its root file
systems and the bootloader are written to MRAM once and run in place
from there. Nothing is downloaded at boot.

## Status

Everything below has been checked in the emulator. The DMA, floppy,
SCSI and Ethernet cards have not been built, and the sound card's
driver has not run on the real card: those drivers have run against
the emulator's models only.

| Card | Device | Needed | What works |
|---|---|---|---|
| CPU, monitor, MMU (28-bit), MRAM, SRAM | | yes | Boot from MRAM, the kernel in place; 16 MB for every process and 15 MB for the kernel; 128 contexts, fork, copy-on-write, no-execute, referenced and modified kept by the pmap |
| SDRAM | | | 128 MB (or 112 MB) above the first 16 MB, found by the RAM probe |
| Serial (MC68681) | `duart0`: `ttyd0`, `ttyd1`; up to four cards | yes | Console and a second login at 38400 baud; speed, parity and RTS/CTS per line; SLIP and PPP; the clock when there is no PI/T |
| PI/T (MC68230) | `pit0` | no | The 50 Hz clock, and time in 4 us steps |
| FPU (MC68881/2) | `fpu0` | no | Programs linked with libfp882; a state for each process |
| Sound | `snd0` | no | A program maps the card's register page |
| DMA (MC68450) | `dmac0` | no | Moves the data of the three cards below; with and without the page map |
| Floppy (WD2793) | `fdc0`: `fd0`, `fd1` | no | 8" single and double density, `fdformat`, writable FFS |
| SCSI (53C90A) | `esp0`: `sd`, `cd`, `st` | no | Disks, CD-ROM, tape |
| Ethernet (Am7990) | `le0`, `le1` | no | IPv4 with ARP; the monitor can load the image over it |

**Works**
- Boot from MRAM: the bootloader checks the checksum of the kernel
  and starts it in place, with text read-only in MRAM. The image
  header is version 2 of the hardware repository's format, so the
  monitor can also fetch the image from the network or a disk.
- Test boot (`t` at the bootloader's prompt): the kernel runs its
  crypto self-tests and the rootfs checks itself with `fsck_ffs` and
  an `mtree` list of every program's checksum. `sh /etc/rc.test` runs
  the rootfs check at any time.
- Reboot through the monitor, including after a panic.
- Autoconfiguration: every card is found in any slot by its
  identifier byte, the serial card (by the bootloader too, for the
  console), the PI/T and the FPU card included. A card that is
  missing leaves its device unattached. Only the serial card is
  needed.
- The clock is the PI/T's timer, or the serial card's when there is no
  PI/T; see "Clock and Performance" below.
- IPv4 over a serial line, SLIP (`slattach`) and PPP (`pppd`), with
  `chat` and `tip` to drive an AT modem, and over Ethernet (`le0`);
  see "Networking" below.
- SCSI disks, CD-ROM and tape (`sd`, `cd`, `st` on `esp0`); see "SCSI"
  below.
- 8" floppy disks (`fd0`, `fd1`): the usual single and double density
  formats, `fdformat`, and FFS file systems that can be written; see
  "Floppy Disks" below.
- The DMA card (`dmac0`) moves the data of the floppy, SCSI and
  Ethernet cards when it is there and works; each of the three goes
  on without it, by the CPU. See "DMA" below.
- Floating point on the FPU card for programs linked with libfp882
  (`sys/arch/cmmc68/fp882`). Each process has its own FPU state; see
  "Floating Point" below.
- The sound card's register page can be mapped by a program
  (`/dev/snd0`); see "Sound Card" below.
- A context-based pmap using all 128 MMU contexts, with fork and
  copy-on-write. Up to 250 processes (`NPROC`), fewer on a machine
  with less RAM (one for 128 KB: 58 with the root in MRAM, 106 with
  the root on a disk, 250 with the SDRAM card); after that, fork fails
  with EAGAIN.
- Multi-user boot to a login on the console and on the serial card's
  second line (`ttyd1`, enabled in `etc/etc.cmmc68/ttys`), both at
  38400 baud.
- A static crunched root of 87 programs, with make, Lua, mandoc and
  file transfer (see "Root File Systems"), read-only, with tmpfs on
  `/tmp`, `/var` and `/dev`.

**Not yet**
- Nothing has run on a real DMA, floppy, SCSI or Ethernet card. The
  DMA card cannot work with the CPU card as it is drawn (DMA.md
  section 2); the driver finds that out when it attaches and leaves
  the card alone.
- A serial, PI/T or FPU card as built before it had an identifier
  byte is not found (with such a serial card the bootloader stops
  without a word: it has no console). One PI/T and one FPU card are
  used; of serial cards, four.
- The system boots from MRAM or from a SCSI disk (the monitor's `boot
  scsi`), not from a floppy disk: the image is larger than one.
- The kernel needs the MMU card with the 28-bit physical address
  (`hw/MMU/extended_address_plan.md` in the hardware repository). The
  first MMU card is no longer supported: the bootloader stops with a
  message when it does not find the new card's identifier.
- The rescue root (initrd) is shelved; see "Physical Memory".
- Without the DMA card, floppy data is moved by the CPU with
  interrupts off, one sector at a time. Serial input is lost during a
  transfer, and formatting a track stops the clock for up to a third
  of a second.
- Without the PI/T the time of day moves in 20 ms steps.
- Exec is slow: starting a command from the shell costs about 4M
  cycles (0.5 s at 8 MHz). See `sys/arch/cmmc68/test/PERFORMANCE.md`.
- The userland itself is still soft-float: only programs linked with
  libfp882 use the FPU card, and such a program needs it.
- The 512 KB of spare MRAM is simply given to UVM as ordinary pages.

## Building

Build the cross-toolchain first (one-time):

```bash
./build.sh -U -m cmmc68 tools
./build.sh -U -u -m cmmc68 distribution   # headers and static libraries
```

`distribution` installs the headers and libraries the crunched roots
link against. Its last step, `checkflist`, compares what was installed
with the set lists; the port's are `distrib/sets/lists/base/md.cmmc68`
and `comp/md.cmmc68` (a header added to `sys/arch/cmmc68/include/Makefile`
needs a line in the second). `-u` skips the tree-wide `cleandir`.

Then use the wrapper script in the cmmc-68 top project directory (wip/not included):

```bash
./netbsd/build.sh            # boot + initrd + rootfs + kernel + MRAM image
./netbsd/build.sh kernel     # kernel only, then re-make the image
./netbsd/build.sh initrd     # initrd only
./netbsd/build.sh rootfs     # rootfs only
./netbsd/build.sh image      # re-make the image from existing parts
./netbsd/build.sh clean
```

The wrapper runs `sys/arch/cmmc68/stand/mkmram.py`, which writes:

| File | Contents |
|------|----------|
| `cmmc68-mram.bin` | Whole MRAM image (write to PA 0 with the monitor) |
| `mram-boot.bin`, `mram-kernel.bin`, `mram-initrd.bin`, `mram-rootfs.bin` | Single slots, so one part can be re-written without rewriting the others |
| `netbsd.gdb` | Kernel with full DWARF, for debugging crash dumps (never loaded) |

**The entropy seed.** The board has no source of random numbers.
`mkmram.py` writes 512 bytes from the build machine's generator into
the kernel's `cmmc68_rndseed`, new for every image it makes, and the
kernel enters them as its seed at the start of autoconfiguration
(`entropy: entering seed from bootloader with 4096 bits of entropy` in
`dmesg`). Two things to know about it: it is in the image file, so
whoever has the image has the seed; and it is the same at every boot of
one image, so two boots differ only by what the kernel gathers itself
(interrupt times). With `--no-seed` the image has none (two builds of
one kernel are then the same file) and the kernel tells its pool it is
full from a few words of system state, as it did before: that keeps
programs from waiting for entropy and is worth nothing as a secret.

The kernel takes no entropy samples from disks, tapes or terminals
(`options RND_NO_COLLECT_DEVICES`; they cost a third of a second once a
minute and count for nothing), so the image's seed is all the pool
starts with. On the disk root `/etc/rc` adds a seed file to it,
`/var/db/entropy-file`: `rndctl -L` enters the file and writes a new
one in its place at every boot, and `/etc/rc.shutdown` saves once
more, so no two boots of an installed system start alike. The first
boot has no file and makes one. The MRAM root is read-only and has
only the image's seed.

`mkmram.py` reads the layout from `cmmc68_mem.h` and the section
boundaries from the kernel ELF. It fills in the bootloader header
(sizes, default root, flags, checksums of the kernel and the initrd)
and refuses images that
don't fit their slot. Useful options:

- `--default-root initrd|rootfs|disk`
- `--single`
- `--no-checksum`

With the wrapper, pass them through `MKMRAM_FLAGS="..."`.

To run in the emulator: `sim -log system cmmc68-mram.bin`. The
console is on the PTY that the emulator reports as `DUART Channel A`.

**Constants live in one place:** `sys/arch/cmmc68/include/cmmc68_mem.h`.
It holds physical and virtual layout, MRAM slots, console baud and DUART
divisors, boot flags and header offsets. It contains only plain
`#define`s, so the kernel C code, `locore.s`, the bootloader (`boot.S`
goes through cpp) and `mkmram.py` all read the same file. `vmparam.h`,
`mmu.h` and `duartreg.h` derive their values from it.

## Physical Memory

| PA Range | Device | Use |
|----------|--------|-----|
| 0x000000-0x7FFFFF | MRAM 8 MB (non-volatile, 0 ws) | MRAM image, see below |
| 0x800000-0xBFFFFF | SRAM 4 MB (0 ws) | Kernel .data/.bss, lwp0 u-area, msgbuf; then free pages |
| 0xFC0000-0xFCFFFF | MMU | Table window 0xFC0000, control register 0xFC4001, identifier 0xFCFFFF. Supervisor cycles only; the card answers them itself, whatever the tables say |
| 0xFD0000-0xFDFFFF | I/O | Sixteen 4 KB card slots. Every card is found in any slot by the identifier byte at the end of it (as the cards come: DMA 0xFD4000, floppy 0xFD5000, FPU 0xFD6000, sound 0xFD7000, SCSI 0xFD8000, serial 0xFD9000, PI/T 0xFDA000). Ethernet cards likewise in the four 64 KB slots at 0xF80000-0xFBFFFF. See `cmmc68/mainbus.c` |
| 0xFE0000-0xFEFFFF | Monitor ROM | Cold start at 0xFE0200 |
| 0xFF0000-0xFFFFBF | Monitor SRAM | Reboot trampoline |
| 0xFFFFC0-0xFFFFFF | MFP | Monitor's MFP (IRQ7) |
| 0x1000000-0xFFFFFFF | SDRAM card, if fitted | Free pages. 128 MB at 0x8000000, or 112 MB at 0x1000000 with its jumper; reached only through the MMU |

The table is the standard configuration, and the bootloader and
`mkmram.py` assume it. The kernel does not: nothing tells it how much
memory there is, so `pmap_ram_init()` probes the physical address space
of 256 MB, less the I/O space at 0xF00000, in 256 KB steps
(`CMMC68_RAM_PROBE_*`), reading one
byte of each step through a scratch mapping. A bus error means the step
is not populated; a successful read means it is RAM. Everything found,
minus the MRAM image slots and the kernel's own SRAM, goes to UVM, so
memory added anywhere is used without a rebuild.
The populated ranges are printed at boot (`RAM: ...`) and are what
`/dev/mem` allows access to.

The MRAM image is laid out in slots. Offsets are `MRAM_*` in
`cmmc68_mem.h`:

```
+0x000000  boot      4 KB    512-byte header (version 2) + PIC bootloader
+0x001000  kernel    1.5 MB  netbsd.bin: text+rodata run in place (RO),
                             followed by the .data image
+0x180000  initrd    0       static crunchbin root (rescue): shelved
+0x180000  rootfs    6 MB    static crunchbin root (default)
+0x780000  free      512 KB  given to UVM as ordinary pages
                             (CMMC68_MRAM_FREE_TO_UVM)
```

The header is version 2 of `docs/bootloader_image_format.md` in the
hardware repository (`BH_*` in `cmmc68_mem.h`, the values in
`stand/boot/boot.S`): a description of the image that a loader reads,
not part of what it loads. The body is everything behind the header; its
load address and entry are `0x200`, so an image that is already in MRAM
is started where it is. The header asks for two cards by identifier,
the serial card (the PI/T is used when it is there and not needed) and
the MMU card, and three address ranges (MRAM, SRAM, monitor card); the
monitor does not start the image if one is missing, and leaves the MMU
alone for an image that names it. The bootloader looks at the MMU
card's identifier itself as well.
The loader passes the header's address in `%a0`. When that is not the
start of the image (the monitor fetched the image from the network or a
disk and put only the body in place), the bootloader copies the header
to the image base first, so that the image is whole in MRAM and is found
there at the next start. A monitor or simulator from before version 2
refuses this image.

The initrd is shelved (2026-12-23) while the root is in MRAM and the
kernel grows by the SCSI driver: its slot has no room, `mkmram.py` is
run without `--initrd`, and the bootloader's `i` key finds an empty
slot and boots the rootfs. Nothing was removed: `distrib/cmmc68/initrd`
still builds, and giving `MRAM_INITRD_SIZE` room again brings it back.
The kernel is 1.27 MB of its 1.5 MB slot, the rootfs image 5 MB of its
6 MB; raise `IMAGESIZE` in `distrib/cmmc68/rootfs/Makefile` when it
fills.

Mapping is per page, so any MRAM page can back any VA. Text and the root
images are read-only in MRAM, which is safest while there is no other
storage. Everything writable is in SRAM, apart from the residual MRAM
pages handed to UVM. The only advantage SRAM has over MRAM is extra
capacity, so MRAM is spent on read-mostly data.

## Virtual Address Space

4 KB pages, and two address spaces of 16 MB: the kernel's and the
running process's. The MMU translates supervisor cycles with contexts
0 and 1 and user cycles with the process's context, so the same number
is a different place in each.

The kernel's own space is two tables. What the CPU fetches (opcodes,
extension words, PC-relative operands) goes through context 1, every
other supervisor cycle through context 0. The kernel's text is mapped
in context 1 only, so the 1.1 MB of addresses it is linked at are
ordinary dynamic kernel memory to a data cycle: the kernel's code
costs it no address space. Rodata, data, bss and everything dynamic
are in context 0 only, and cannot be run.

```
          Kernel (context 0, data)              Process (its context)
0x000000 ┌─────────────────────────────┐       ┌─────────────────────────────┐
         │ unmapped (null pointers)    │       │ unmapped (null pointers)    │
0x010000 ├─────────────────────────────┤ 0x1000├─────────────────────────────┤
         │ Dynamic VA (text's numbers),│       │ text, data, heap, mmap,     │
         │ rodata, data, bss, then     │       │ stack: 16 MB less two pages │
         │ dynamic VA: 15 MB           │       │                             │
0xF00000 ├─────────────────────────────┤       │                             │
         │ I/O, identity mapped        │0xFFF000├────────────────────────────┤
0xFFFFFF └─────────────────────────────┘       │ FPU card, for its owner     │
                                               └─────────────────────────────┘
```

Context 1 has the kernel's text at 0x010000 and the monitor's ROM and
SRAM at 0xFE0000 (the kernel restarts through the ROM, and the
monitor's MFP interrupt handlers stay in use), and nothing else. Three
things follow from text being out of reach of data cycles:

- The kernel is compiled with `-fno-jump-tables`. The compiler puts a
  `switch` table in text and reads it with an absolute address, a data
  cycle; without the option the first `switch` with a table faults.
  (PC-relative reads are program cycles and would be fine.) It costs
  400 bytes of text. Assembly must not keep data in `.text` either;
  none does.
- `/dev/kmem` does not have the text: the image as it sees it starts at
  `etext`. `/dev/mem` has it, in the MRAM kernel slot.
- A fetch by the kernel from an address that is not in context 1 is a
  bug, not a page fault (`buserr10`), and there are no loadable
  modules: their code would have to be mapped there.

The kernel reaches a process's memory with `moves` (`copyin`,
`copyout` and the rest of the shared `m68k/m68k/copy.s`): the MMU
translates a `moves` with a user function code as a user cycle. A
fault says whose address it is the same way, by the function code in
the exception frame (`buserr10` in `locore.s`).

A `moves` copy is slow: each long word goes through a data register,
at about twice the cycles of a block copy, and neither `movem` nor an
unrolled loop can be used. So `copyin` and `copyout` are the port's (`pmap.c`), and the
shared ones are `copyin_moves` and `copyout_moves` (renamed where
`copy.s` is assembled, in `conf/Makefile.cmmc68`; no shared file is
changed). From 256 bytes of a page up, the process's page is borrowed
into a scratch slot of the kernel's own table, as a page is for
clearing, and copied with `memcpy` at 19 cycles a long word. That is
done only where nothing can fault: the process's entry must be mapped,
user, and writable for `copyout`, and the kernel's end must be mapped
as well, because it can be pageable memory and a fault there could
sleep while the page is borrowed. An entry of the process's that is
waiting for its first write or next access (below) is given it here.
Where one of the conditions fails, 16 bytes go through `moves`, whose
fault brings the missing page in, and the rest of the piece is tried
again: the kernel's end of a file read is a window that has nothing
mapped until its first fault, and without the second try the first
page of every 8 KB of a file went through `moves` whole.
Everything else (a page not
yet there, copy-on-write, a read-only page, short copies, strings)
goes through `moves` as before, a page at a time, which resolves the
fault or returns EFAULT. `test/copytest.c` checks both ways; it fails
if the write check is taken out. `pread` of 4 KB went from 78,000
cycles to 61,000.

The root image is not mapped at all. md(4) reads it from MRAM by
physical address (`MEMORY_DISK_PHYS`), a page at a time through a pmap
scratch slot, and refuses writes (`MEMORY_DISK_RDONLY`), so no RAM copy
of the image is made and no kernel VA is spent on it. The pages of a
file that is run or read are copied into RAM like those of any disk
file (the page cache). Mapping them from MRAM in place was tried and
taken out again: it freed 1.1 MB of RAM but needed 50 lines in four
shared UVM and genfs files; see "Boot time" in
`sys/arch/cmmc68/test/PERFORMANCE.md`.

### Kernel VA

| VA Range | Backing | Contents |
|----------|---------|----------|
| 0x010000-0x120FFF | MRAM kernel slot | text + rodata (RO, executable) |
| 0x136000-0x153FFF | SRAM 0x800000- | .data + .bss (RW) |
| 0x154000-0x157FFF | SRAM | lwp0 u-area + msgbuf (`CMMC68_KSTATIC_EXTRA`) |
| 0x158000-0xEF7FFF | dynamic | kmem arena, exec/pager maps, UBC, u-areas |
| 0xEF8000-0xEFFFFF | | pmap copy/zero scratch pages |
| 0xF00000-0xFFFFFF | identity | I/O (RW); the monitor's ROM (RO, executable) and its SRAM (RW, executable) |

(Addresses are for the current kernel; `mkmram.py` prints them. .data
follows text by its offset in the MRAM image.)

The kernel has 15 MB of address space. The image takes about 1.3 MB
(140 KB of it is the network code; 1.5 MB for `CMMC68_DISK`, which
has NFS), and only the 200 KB of it that is not text (rodata, data, bss) takes
address space, which leaves more than 14.5 MB of dynamic VA: with the
5 MB kmem arena taken out, 9.1 MB of kernel_map are free at an idle
login of the MRAM root, and 6.7 MB with a 128 MB SDRAM card (its
`vm_page` array takes 2.8 MB). While
the kernel shared the 16 MB with the processes it had 4 MB, then 5,
and ran out; the sizes below are from then and are now what RAM can
afford, not address space. The base is `CMMC68_KERNBASE` in
`cmmc68_mem.h`, and `kern.ldscript`, `Makefile.cmmc68` and the
`TEXTADDR` of the config repeat it.

| Part of the dynamic VA | Size |
|------|------|
| kmem arena (pools, kmem) | 5 MB of address space, RAM as it is used; about 700 KB used at an idle login |
| exec_map | 64 KB (`ARG_MAX`, with `MAXEXEC` = 1) |
| pager_map | 64 KB (`PAGER_MAP_SIZE`): one 16-page read, the largest a page fault asks for |
| UBC windows | 256 KB (32 x 8 KB) |
| The rest of kernel_map | u-areas (8 KB per LWP, about 24 kernel threads; 2 MB for 250 processes), buffer cache pages (a 64th of RAM, between 128 KB and 2 MB), pipe buffers |

The kmem arena and RAM both limit the process count. Measured, a
process costs about 12 KB of kmem (proc, lwp, vmspace, map entries, file
table, sigacts) plus an 8 KB u-area, and at least 8 KB of user memory
(see "Private pages" below), and walking the whole root file
system grows the vnode caches by about 140 KB. When the arena runs out,
allocations sleep, which looks like a hang: with the 1,728 KB arena
the kernel had until 2026-12-29 and the process limit raised by hand,
a machine with the SDRAM card stopped answering at about 90 sleeping
processes. The limit is therefore kept under what the arena carries:
`NPROC=250` in the config, and `cpu_startup()` lowers `maxproc` to one
process for 128 KB of RAM. Filling the table with sleeping processes
(2026-12-29) ends in fork returning EAGAIN every time: at 50 with the
root in MRAM (7.5 MB of RAM), with 3.7 MB of the arena free, and at
240 with the SDRAM card, with 1.8 MB of the arena and 3.7 MB of
kernel_map free.
Since the crunched binary's layout was changed (2026-12-23) the
process table fills before RAM runs out when the processes are
small; before, RAM was gone at 24 sleeping processes.

**Out of memory.** NetBSD has no out-of-memory killer that picks a
victim. When a process takes a page fault that needs a new page (a
first touch of data or stack, or a write to a page still shared after
a fork), no page is free, there is no swap to make room and too few
file pages are left to be worth waiting for (`uvm_reclaimable()`),
`uvm_fault()` returns ENOMEM and the trap handler kills that process:
`UVM: pid 51 (sh), uid 0 killed: out of swap`. So what dies is
whatever runs and touches memory next, not what holds the memory. A
process that sleeps on its memory never faults and is never killed;
the shell somebody types at forks for every command and writes to
its stack right after, so it is among the first. In the load test
the kernel killed login shells, children of `init` on their way to
becoming `getty`, and the commands that were to show what was going
on, while the sleeping processes that held the memory stayed. `init`
starts a new `getty`, and the machine is usable again once the
memory is given back, which may take a `kill` typed at a shell that
can still run its builtins. There is no swap to add here; what would
help is to refuse the fork instead (a limit on processes that goes
by free memory), which the port does not do. What is free can be
read at any time:

```
# sysctl machdep
machdep.kva_free = 11564
machdep.kmem_free = 988
machdep.selftest = 0
```

(KB; an idle login of the MRAM root, 2026-12-29.) The sizes are in `include/param.h`. Other
knobs: `MAXPHYS` / `MAXBSIZE` are 16 KB (FFS blocks > 16 KB can't be
mounted).

`ARG_MAX` is 64 KB instead of 256 KB (`sys/syslimits.h`, for the 68010
only), so the arguments and environment of an exec are limited to that;
`sysctl kern.argmax` and `sysconf(_SC_ARG_MAX)` report it.

### User VA

Programs link at 0x1000; page 0 is an unmapped NULL guard.

```
0x000000  NULL guard (unmapped)
0x001000  text, data, bss; brk() grows up
          +1 MB gap (CMMC68_MMAP_GAP), then the first mmap
          ...  mmap arena
0xEFF000  stack reservation (MAXSSIZ = 1 MB), 512 KB initially
          accessible (DFLSSIZ); 64 KB guard below it
0xFFF000  USRSTACK, the end of user space (CMMC68_USER_END)
0xFFF000  the FPU card's registers, while the LWP owns the 68882
```

A process has the 16 MB to itself: nothing of the kernel is in it, and
an address the kernel uses is free for the process. `test/mmutest.c`
maps and uses pages at the kernel's addresses and 12 MB in one piece.
The address bus has 24 lines, so the 68010 ignores the top byte of a
pointer; a system call given such a pointer reads and writes the page
the low 24 bits name, if the process has one there.

`VM_DEFAULT_ADDRESS_BOTTOMUP` returns `data end + CMMC68_MMAP_GAP`, so
the first mmap leaves room for brk() to grow. (Back when the userland was
dynamically linked, exec_elf put ld.elf_so exactly there; without the
gap it collided with the program's data segment and every dynamic exec
failed with ENOMEM.)

| Limit | Default | Maximum |
|-------|---------|---------|
| Data  | uncapped (VM_MAXUSER_ADDRESS) | same |
| Stack | 512 KB | 1 MB (exec reserves MAXSSIZ up front) |

## MMU and pmap

The card (`include/mmu.h`; `hw/MMU/extended_address_plan.md` in the
hardware repository):

- 128 contexts of 4096 entries, 4 KB pages, a 28-bit physical address
  (256 MB).
- An entry is a long word: a flag byte and a 16-bit page number.
  Flags: `EX(3) RW(2) U(1) M(0)`. M means mapped. Bits 4 to 7 are
  storage: the card keeps what is written there and never looks at
  it.
- A supervisor cycle is translated by context 0 if it is a data cycle
  and by context 1 if it is a program cycle, whatever the context
  register holds. A user cycle, and a `moves` with a user function
  code, by the register's context.
- U allows user cycles. RW and U are independent, so a supervisor
  write to a read-only page faults.
- EX allows cycles in program space: instruction fetches and
  PC-relative reads. A mapping gets it only with `VM_PROT_EXECUTE`, so
  data, heap and stack are not executable (`test/nxtest.c`). The
  bootloader gives it to the kernel's text and to the monitor's ROM
  and SRAM (its MFP interrupt handlers stay in use, and it has code in
  its SRAM), nothing else.
- The card never writes an entry. It has no Referenced and no
  Modified bit; the pmap keeps both itself (below).
- Faults arrive as bus errors. There is no fault register: the
  exception frame has the address, the function code and the
  direction, and the entry says the rest.
- Control register 0xFC4001 (reads back what was written): bit 7 =
  enable, bits 0-6 = context. The table of that context is at 0xFC0000, a long word per
  page. The card answers supervisor cycles at 0xFC0000-0xFCFFFF
  itself; they are not translated.

The pmap (`cmmc68/pmap.c`) uses the contexts directly, with no
software page tables:

- **Contexts 0 and 1 are the kernel's**, data and text. The pmap only
  ever changes context 0; context 1 is as the bootloader built it,
  less the rodata. User pmaps get a context on first
  activation. When all 126 are in use, the least recently used one is
  stolen: its mappings are removed and it reloads by faulting. The
  current context and wired pmaps are never stolen. A context switch is
  a single register write.
- **Nothing is shared between contexts.** A kernel mapping is one
  entry in context 0, and a new process needs no entries copied. A
  context that is free has no valid entry; one that has never been
  used is cleared when it is first allocated.
- **The window.** The pmap keeps the register's value in a variable
  of its own (the register reads back, but the copy is what the rule
  below is about). At rest it is the running process's context, which user
  cycles and `moves` need. To change another table the pmap points
  the register at it and puts it back; the kernel's own cycles do not
  depend on the register, so this is done with interrupts enabled,
  and an interrupt handler that maps a page does the same. The
  register is written every time, also when the kept value already
  matches: a handler that runs between the two stores must not find
  a value the register does not have yet.
- **PV lists** (from a pool) track every managed mapping, for
  page_protect and remove and to find a page's entries. The same
  records are on a second list, their pmap's. With no table of its own
  to look at, that is how a pmap knows what it maps: exit and exec
  take the address space apart from the list (`pmap_remove_all()`),
  one write for each page that is mapped, where they used to read the
  table through the window up to the stack's entries at its far end.
  So does a context that is stolen. `fork`+`exit` went from 449,558
  cycles to 417,253 and `exec` from 3,096,000 to 2,776,000. (A
  per-context epoch on the card, one write to unmap everything, was
  tried in the emulator and was slower than this: every look at an
  entry has to compare the epoch.)
- **Referenced and modified** are the pmap's own: the card has neither
  bit and never writes an entry (the card's design dropped them on
  2026-12-29; they made it too dense to route). Two of the entry's
  spare flags stand in. A mapping that may be written, of a page not
  yet modified, has `PTE_WANTW` in place of the write flag: the first
  write is a bus error that `pmap_fault()` settles by noting Modified
  and setting the flag. A page entered because of a write (zero fill,
  copy on write: nearly all) is modified from the start, and so is
  one the kernel maps writable for itself. To ask again, UVM calls
  `pmap_clear_modify()`, which turns the write flags back. Referenced
  is noted when a page is entered because of an access;
  `pmap_clear_reference()` takes the mapped flag from the page's
  mappings and leaves `PTE_WANTM`, and the next access is a bus error
  that puts it back. Both are asked for only when memory is short:
  from reset through the system workloads of `test/perf.py` the pmap
  takes a handful of these faults, and `test/pagetest.py` is the test
  where they run.
- **Faults** (`pmap_fault()`). The shared `trap()` only knows read
  and write faults, so three cases are settled by looking at the
  entry. A read fault on a mapped page can only be a fetch from a page
  without EX: UVM is asked for execute access, which ends in SIGSEGV
  or in the page being entered again with EX. A fault on an entry that was
  waiting for the access (`PTE_WANTM`, `PTE_WANTW`) gives it its flag
  and runs the instruction again. A
  fault that the entry allows was not the MMU's: nothing answered at
  the physical address, and the process gets a signal instead of
  faulting for ever.
- `-DCMMC68_PMAP_NCTX=n` limits the number of contexts the pmap uses,
  to exercise stealing.

The emulator has to be one built since its CPU core drops its
prefetched word when the processor changes mode. User and kernel
programs are now at the same addresses, and an older `sim` could run
a prefetched user instruction at an exception handler's address: an
interrupt just after a `jsr` at user 0x1013E was served by a user
`lea` at the kernel's 0x10142, and processes died or the kernel
panicked at random under disk load. The hardware refills its
prefetch on every exception; the kernel does nothing about this.

The pmap was stress-tested in the emulator with 16 and with 128
contexts (`test/pmaptest.c`). The test forks until the process table is
full (55 concurrent children with the 58 processes its 7.5 MB allow; 37 with `NPROC=40`), checked
copy-on-write of .data and bss in every child, and went past the
process limit. `test/mmutest.c` tests the address space and the `tas`
fault, `test/copytest.c` the copies between the two address spaces.

## Boot Sequence

1. **Reset**: the ROM overlay provides the first vectors and turns itself
   off. The monitor at 0xFE0200 enters the MRAM image at +0x200, with the
   MMU off. The `reset` instruction re-enables the overlay, so a kernel
   reboot goes back through the monitor.
2. **Bootloader** (`stand/boot/boot.S`, 4 KB, PIC, never writes to MRAM):
   1. Finds the serial card (the first 4 KB slot, by rising address,
      with the serial card's identifier) and sets its channel A, the
      console, to 38400 8N1. Without one it stops.
   2. Validates the header magic and the kernel checksum (0.65 s; a
      bad kernel stops the boot), then the initrd checksum (0.76 s;
      `Initrd: checksum MISMATCH` is a warning, because the rootfs
      may be what is wanted).
   3. Gives a ~1.5 s prompt: `[i]nitrd [r]ootfs [d]isk [s]ingle [t]est`
      (`d`: the root is `sd0a`, see "Root on a SCSI disk"). `t`
      is a test boot, for an image as built or a machine in doubt:
      see "Test boot" below.
   4. Copies the kernel .data image to SRAM 0x800000.
   5. Checks the MMU card's identifier and builds contexts 0 and 1,
      the kernel's address space for data and for program cycles:
      - context 0: text and rodata (MRAM, RO), data/bss (SRAM, RW),
        I/O (identity)
      - context 1: text and rodata (MRAM, executable), the monitor's
        ROM and SRAM (executable)
      - everything else invalid

      It does not know where text ends; the kernel takes its text out
      of context 0 and its rodata out of context 1 (`pmap_bootstrap2`).
   6. Enables the MMU and jumps to KERNBASE.
3. **locore.s**:
   1. Saves the handoff registers:
      - d1 = image PA
      - d2 = flags
      - d3/d5 = root size/PA (d4 is reserved, 0)
   2. Clears bss.
   3. `pmap_bootstrap1()` reads the bootloader's PTEs to find where text
      and data really are.
4. **Kernel init**:
   1. `pmap_bootstrap2()` probes for RAM and loads what is free (SRAM
      past the kernel, residual MRAM, any extra RAM) into UVM.
   2. Autoconfiguration: mainbus has read the identifier byte of
      every slot (for the console, before anything is printed) and
      attaches what it found through `config_search`.
   3. Mounts md0 from the root image's physical address.
   4. Starts `/sbin/init`.
5. **Userland**: `/etc/rc` runs `rcinit`, which mounts tmpfs on `/tmp`
   (1 MB), `/var` (512 KB) and `/dev` (64 KB, filled from `/etc/dev`)
   because the root is read-only, and names each step on the console.
   Then init starts getty on both serial ports. It is one C program
   (`distrib/cmmc68/rcinit`) and not shell commands because every
   program started costs most of a second: the same steps as a script
   took 8.7 s, `rcinit` takes 3.9 s. On the default root it also leaves
   `ifconfig lo0` and `dev_mkdb` running at the lowest priority: the
   device name database is only a cache (it makes `ps` about twice as
   fast), and building it takes 2.5 to 6.6 s of CPU, so nothing waits
   for it.

The login prompt comes 23.7 s after reset in the emulator (it was
40.6 s before `rcinit` and the self-tests on request); see "Boot
time" in `sys/arch/cmmc68/test/PERFORMANCE.md` for where they go.

### Test boot

`t` at the bootloader's prompt sets a boot flag (`sysctl
machdep.selftest` is then 1) that turns on what a normal boot skips
for time:

```
Self-tests: entropy pool (Keccak), random generator (SHA-256 Hash_DRBG), passed
Self-test: BLAKE2s
...
Starting NetBSD/cmmc68: /tmp /var /dev directories logins
Test: root file system (fsck_ffs) ok
Test: root files (mtree) ok
```

- The kernel's crypto self-tests: 10.4 s.
- `/etc/rc.test`, on the rootfs only (the initrd has the bootloader's
  checksum on every boot). `rcinit` exits 2 on a test boot and
  `/etc/rc` then runs the script; `sh /etc/rc.test` runs it at any
  other time.
  - `fsck_ffs -fn /dev/rmd0` checks the file system's structure
    without writing: 7.6 s. Output in `/var/log/fsck.log`.
  - `mtree -e -p / -f /etc/root.mtree` compares every program and
    data file with a list that the image build writes (type, size,
    link count, CRC): 95 s, nearly all of it the CRC of the 3.6 MB
    program binary at 140 cycles a byte. Output in
    `/var/log/mtree.log`. `/etc`, `/root`, `/var`, `/tmp`, `/dev` and
    `/mnt` are not in the list (`rootfs/mtree.exclude`), because their
    contents are expected to change, and files the list does not have
    are not an error.

A failed test says `FAILED: see` and the log's name, and the boot goes
on to the login prompt, which comes 134 s after reset. This test reads
files through the file system, so it will work unchanged when the root
is on a disk. In the emulator a directory entry pointed at the wrong
inode failed the first test, and one changed byte in the program
binary failed the second.

The default root and single-user mode come from header flags written by
`mkmram.py`. A key pressed at the prompt overrides them.

## Root File Systems

Both images are big-endian FFS with 4 KB blocks, mounted **read-only**
from MRAM:

- `distrib/cmmc68/initrd/`: a static crunchbin of 22 boot essentials
  (init, sh, getty, login, mount, mount_tmpfs, ls, ...). This is the
  rescue root.
- `distrib/cmmc68/rootfs/`: a static crunchbin of 87 programs.
  This is the default root. Beyond the initrd set and the usual
  utilities (cp, mv, ps, df, sed, awk, grep, find, diff, less, bc, ...)
  it has:

  | For | Programs |
  |---|---|
  | Editing | `vi`, `ed` |
  | Documents | `mandoc` (formats mdoc and man input for the terminal) |
  | Calculation | `bc`, `awk`, `lua` |
  | Development | `make` (with `/usr/share/mk/sys.mk`), `patch`, `diff` |
  | Serial lines | `tip`/`cu`, `chat`, `rz`/`sz` and the X/YMODEM variants |
  | Network | `ifconfig`, `route`, `arp`, `ping`, `traceroute`, `netstat`, `nc`, `slattach`, `pppd` |
  | Floppy disks | `fdformat` (with `/etc/floppytab`), `newfs`; `mount`, `fsck_ffs` and `dd` do the rest |
  | Other | `top`, `rogue` |

  `rz`/`sz` (lrzsz) are not part of the NetBSD tree and their source
  is not in this repository: `distrib/cmmc68/extra/fetch.sh` downloads
  it (the checksum is in the script) and the makefiles in
  `distrib/cmmc68/extra/` build it. They are in the image when the
  source has been fetched (`list.extra`); see BUILDING.md. Other
  programs from outside the tree can be added the same way. `pppd` is built by `distrib/cmmc68/pppd` from the tree's
  sources without the features that need OpenSSL or libpcap, which
  leaves PAP, CHAP-MD5 and EAP-MD5.

  The crunchbin is 3.6 MB, `ifconfig` (not crunched, see "Private pages") 0.4 MB, and the image has about 1.1 MB free.

The userland is entirely static. Both images link their crunchbin
against libhack, which replaces jemalloc (it doesn't work on this
machine) and the large locale and passwd code. There are no shared
libraries. 68010 PIC needs toolchain changes (gcc loads the GOT pointer
with a 16-bit offset, and binutils has no 68000 PLT). Even with those, a
dynamic exec measured about 10 times slower than a static one, because
ld.elf_so spends ~3.4 s of CPU time relocating libc on every exec. A
single crunchbin still shares its text between all processes through
the page cache.

**Private pages.** A crunched binary has one `.data` and one `.bss`
for all its programs (80 KB and 690 KB in the rootfs), and every page
of them that a process writes to, or of `.bss` that it reads, is 4 KB
of RAM of its own. With the linker's default order the dozen
variables that crt0 and the C library touch before `main()`
(`__progname`, `environ`, `errno`, the atexit list, the stack guard,
the TLS set-up) were on eight different pages, so a `sleep` had 13
private pages. `distrib/cmmc68/common/crunch.ldscript`, used for both
images, is the default script with those objects together at the end
of `.data` and the start of `.bss`, followed by malloc, stdio and the
rest of the C library: that alone took `sleep` to 5 private pages. The page with
those variables is the one where `.data` ends, which the kernel
copies for every exec anyway. Which code touches which page was
found with a trace in the emulator's MMU (the last PC for every data
address, per context); the script's comment lists the objects.

Three of those 5 were `ifconfig`'s: it registers its address families
and keywords from twelve constructors, and in a crunched binary
those run at the start of every program. So `ifconfig` is the one
program that is not crunched: the rootfs Makefile links it as a
static binary of its own (`/sbin/ifconfig`, 423 KB, which is 372 KB
more of the root file system than it took inside the crunched
binary; running it needs about 290 KB, most of that its text in the
page cache). A `sleep` now has 2 private pages, the one above and
its stack, and 16 of them cost about 200 KB of user memory instead
of 840 KB.

Anything that needs to write goes to tmpfs (`/tmp`, `/var`). `/dev` is
a tmpfs too (about 12 KB), so that login and pty users can change a
node's owner and mode. `rcinit` fills it from `/etc/dev`, a second set of
nodes that the image build makes from the same device list. A
read-write mount of md0 fails with EROFS.

### Root on a SCSI disk

`distrib/cmmc68/disk` makes a third root, for a disk: not a choice of
programs but as much of NetBSD as the machine can run, read-write,
with swap. 583 MB, of which 493 MB are used, 11,100 files and 673
programs.

The root is mounted `noatime,nodevmtime` (`/etc/fstab`). `/dev` is on
it, and without `nodevmtime` every line written to a terminal leaves
that terminal's node to be written at the next 30 s sync: 5 to 6 disk
writes in two minutes of a line a second, none with it (2027-01-02).
A small write is about 30 ms in which no process runs ("Device data
with and without the DMA card" in `test/PERFORMANCE.md`).

```bash
nbmake-cmmc68 -C distrib/cmmc68/extra fetch     # once: sc, dma, popa3d, lrzsz
nbmake-cmmc68 -C distrib/cmmc68/disk            # root.fs and report.txt
./build.sh -U -u -m cmmc68 kernel=CMMC68_DISK   # the kernel with NFS
mkmram.py --boot boot.bin --kernel netbsd --kernel-bin netbsd.bin --out img
mkdisk.py --image img/cmmc68-mram.bin --root root.fs --out disk.img [--swap 32] [--size MB]
```

- **What is in it** is what `build.sh distribution` installed
  (`DESTDIR`), less what the rules in `select` leave out (the test
  suite, Kerberos, libraries for profiling, `/rescue`, the stock
  `rc.d`), less the programs that cannot run. `mkroot.py` measures
  each program (text, data and bss) against the user address space
  less 1 MB of stack and 1 MB of heap, 14 MB, and leaves out what is
  larger: nothing now (`gdb`, 9.3 MB, was out while a process had 10
  MB). `report.txt` in the object directory lists
  what is in, by size, and what is out, with the reason.
- **Built again** (`rebuild.sh`) without Kerberos and TLS, because
  every program is static and carried all of both: `login`, `su`,
  `passwd`, `telnet`, `telnetd`, `syslogd`, `httpd` (4 MB each before,
  0.6 MB after), and `tmux`, which wants a UTF-8 locale that a static
  libc cannot load and is built to do without (`TMUX_NO_UTF8_LOCALE`).
- **From outside the tree** (`../extra`, fetched by checksum): `sc`
  the spreadsheet, `dma` the mail transfer agent (it is `sendmail`,
  see `/etc/mailer.conf`; no daemon, local mailboxes and remote
  delivery, a queue in `/var/spool/dma`), `popa3d` the POP3 server,
  `lrz`/`lsz`. And one from inside: `distrib/cmmc68/smtpd`, 400 lines,
  takes mail from the network for inetd and hands it to `sendmail`;
  it relays only for the addresses in `/etc/mail/relay-from`.
- **Start-up** is one script, `/etc/rc`, with its switches in
  `/etc/rc.conf`: fsck, swap, network (`/etc/ifconfig.le0`,
  `/etc/mygate`), syslogd, NFS client and server, inetd, cron, lpd.
  The 130 scripts of the stock `rc.d` had not finished after a
  quarter of an hour at 8 MHz.
- **Services** in `/etc/inetd.conf`: telnet, ftp, http (bozohttpd,
  pages in `/var/www`), smtp, pop3, finger, daytime, time. None of
  them is encrypted, and root has no password: a machine for a
  private network.
- **The disk**: `mkdisk.py` puts the boot image's header in sector 0
  and the image at 64 KB, where the monitor's `boot scsi` finds it, a
  NetBSD label in sector 2, the root in `a` at 2 MB, swap in `b`, and
  what is left in `e`, unformatted. The image is the one for MRAM
  without a root: its bootloader finds no root image and passes
  `CMMC68_BOOT_ROOT_DISK`, which makes the root `sd0a`, and
  `CMMC68_BOOT_NO_IMAGE`, which gives the 6 MB root slot of MRAM to
  UVM as free memory (13.4 MB free at boot). The same image
  can be written to MRAM, so that only the root comes from the disk.

Not there: a C compiler. The tree's gcc is not built for the m68000
(a static `cc1` is far larger than a program can be here), and the m68k
backend of pcc (`external/bsd/pcc`) writes 68020 and 68881
instructions. `as`, `ld`, `make`, `lex`, `yacc`, `rcs` and `cvs` are
there. Nor `apropos`: its index is made by `makemandb` on the machine,
which has not been tried (`man` itself works).

## Console

DUART channel A at 38400 8N1 (`CMMC68_CONS_BAUD`, ACR 0x00 / CSR 0xCC).
The boot is kept to one 24-line screen. The kernel has no message
timestamps (`KLOG_NOTIMESTAMP`), prints its banner as three packed lines
(`cpu_startup_print_banner()`) and lists the devices that work as
`name@address` in fixed columns, four to a line (`mainbus_note()`, which
each driver calls at the end of a successful attach; the address is
the slot mainbus found the card in). A device that is absent or
failed is not listed. `/etc/rc` reports
its steps on one line as well. The copyright, the kernel's layout and the
usual line per device go to the message buffer only: see `dmesg`.
The bootloader names each of its steps as it starts (checksum, root
prompt, copying data and page tables, MMU on). Two port-side settings
keep shared-code messages off the screen without touching that code:
the entropy pool is seeded at the start of `cpu_configure()`, before
anything asks for random numbers (no `WARNING: system needs entropy`),
and the config says `dumps on none` (no `dumps on md0b`).

Kernel printf is polled. `/dev/console` (major 0 → duart 14,0) and
the `ttyd` lines are interrupt driven, with RX drained in a softint.
Output: the MC68681 has no transmit FIFO, so every character sent is
an interrupt. `duartstart()` hands the interrupt a run of characters
where they lie in the tty's output queue; `duart_fastintr0` to `3`
(`locore.s`) send the next one with three registers saved when a
transmitter is all that asks, and everything else (received
characters, the timer, the end of a run) goes on to `duart_intr()`,
which takes the run off the queue and starts the next. A character
costs about 500 cycles that way, against 5,300 when every interrupt
went through the tty layer (`test/PERFORMANCE.md`, "Serial output").
`test/ttytest.py` checks that output is whole and that Ctrl-S and
Ctrl-C still stop and flush it.
`consinit` sets up channel A for polled output before
autoconfiguration; `duart_attach` then completes the tty/interrupt
setup in the autoconf softc.

## Serial Ports

Each serial card is one MC68681 with two channels, found in any 4 KB
slot by its identifier byte. The first card, by rising address, is
`duart0` and has the console (`ttyd0`, the same line as
`/dev/console`) and `ttyd1`, where `/etc/ttys` runs a second login;
the bootloader finds its console the same way, so the two agree. A
second card is `duart1` with `ttyd2` and `ttyd3`, and so on up to four
cards, one interrupt vector each. The roots have the device nodes to
`ttyd7`, and `/etc/remote` a `tip` entry for each (`tip d4`).
A card from before it had an identifier is not found.

When there is no PI/T card the first serial card's counter/timer is
the system clock; see "Clock and Performance".

All cards interrupt at level 5 and are on the interrupt acknowledge
daisy chain. Each chip answers with its own vector, 0x58 + unit, which
`intr_dispatch()` turns back into the unit. (The emulator raises the
DUART interrupt at level 2; the kernel only looks at the vector.)

Line settings (`stty`, termios):

- **Speed**: 110, 300, 600, 1200, 2400, 4800, 9600, 19200 or 38400.
  The chip has two sets of speeds and one switch between them for both
  of its channels: 19200 is only in one set and 38400 only in the
  other. A line cannot be set to 19200 while the other line of the
  same card is open at 38400, or the reverse (`EINVAL`); the console
  always counts as open at 38400, so `ttyd1` cannot do 19200.
- 5 to 8 data bits, parity, one or two stop bits.
- **Flow control**: `crtscts`. The chip does it itself: the receiver
  drops RTS while its three-character buffer is full, and the
  transmitter waits for CTS.
- **Modem lines**: the card has RTS and CTS only. There is no carrier
  detect and no DTR, so carrier always reads as on, a modem cannot
  signal a hangup, and the modem's DTR input has to be tied on (or
  ignored with `AT&D0`).

## Networking

The kernel has IPv4 (TCP, UDP, ICMP), the loopback interface, the
two serial-line interfaces, SLIP (`sl`) and PPP (`ppp`), and Ethernet
with ARP for the Ethernet card (`le`, below). There is no
IPv6, no packet filter, no bpf and no PPP compression other than Van
Jacobson header compression. `/etc/rc` gives `lo0` its address in the
background.

The cost, measured in the emulator: 140 KB of kernel text (in MRAM,
but 176 KB of kernel address space), about 90 KB of RAM at idle, and
2,800 cycles more per clock tick (15,017 instead of 12,222: 1.7% of
the CPU), because the protocol timers now have TCP and IP to call.

Ethernet (the driver, ARP and the Ethernet layer) is another 33 KB of
kernel text and 4 KB of kernel data on top of that.

**SLIP**, both ends configured by hand:

```
ifconfig sl0 create
slattach -l -s 38400 /dev/ttyd2      # -h as well for RTS/CTS
ifconfig sl0 10.0.0.1 10.0.0.2 up
route add default 10.0.0.2
```

**PPP**, with a modem dialled by `chat`:

```
echo "'' ATZ OK ATDT5551234 CONNECT" > /tmp/dial
pppd /dev/ttyd2 38400 noauth defaultroute connect 'chat -f /tmp/dial'
```

`/etc/ppp/options` already has `lock`, `local` (no carrier detect),
`crtscts` and `noccp`. Without a modem, leave out `connect`. The root
is read-only, so secrets for PAP or CHAP have to be given on the
command line (`user`, `password`).

**A modem by hand**: `tip d2` (or `d1`, `d3`; `/etc/remote`) connects
the terminal to the line for AT commands; `~.` leaves. `rz` and `sz`
transfer files over a login on a serial line.

`test/nettest.py` checks all of this against a simulated modem and
peer; see `sys/arch/cmmc68/test/README.md`.

### Ethernet

**Tested in the emulator only**; the card has not been built. The
test is `test/ethtest.py` (see the test README): ARP, ping in both
directions up to full-size frames, UDP, 256 KB over TCP each way with
the data compared, another station address, the address filter,
down/up, the boot's configuration script, a boot with no cable and
boots with two cards and with a card at the second address only.
Measured with the emulator at the machine's speed: 42 KB/s over TCP
in either direction with `nc` and a file in `/tmp` (75 KB/s in
when `nc` writes to `/dev/null`), and a ping that takes 84 ms where one to `127.0.0.1`
takes 68 ms (most of a ping is the machine itself).

`le0` (`cmmc68/if_le.c`) attaches if the Ethernet card (Am7990 LANCE,
10BASE-T; `docs/ETHERNET.md` in the hardware repository) is in any
of the four 64 KB slots at `0xF80000`-`0xFBFFFF`, where mainbus finds
it by its identifier byte (`0xF90000` is the default). Of two cards
the one at the lower address is `le0` and the other `le1`. The driver proper is NetBSD's machine-independent one
(`sys/dev/ic/lance.c`, `am7990.c`), unchanged, as on the other m68k
ports; `if_le.c` is what knows this card:

- The LANCE has 64 KB of memory of its own and is never a master of
  the system bus. The CPU sees 56 KB of that memory in the card's
  window, and the initialization block, both rings and all buffers
  are there: 32 receive buffers and 4 transmit buffers of 1518 bytes.
  Addresses given to the LANCE are offsets into the window. Every
  frame is copied once between the window and an mbuf, by the CPU.
- CSR3 is BSWP only, as the card's document says.
- The card's CTRL register holds the LANCE in reset until the driver
  sets RUN, and gates its interrupt (INTEN); STATUS has the link
  state, which `ifconfig le0` shows as `status: active` or `no
  carrier`. With the cable out the driver says "no link" once, not
  for every frame.
- Interrupt vector `0x68` (`le1`: `0x69`), written to the card's
  VECTOR register. Two cards can share an interrupt level.
  The level (jumper, 4 as built) does not matter to the driver:
  dispatch is by vector and `IPL_NET` masks up to level 5.
- At attach the driver checks that the packet memory keeps a word at
  both ends of what it uses and that the LANCE answers (CSR0 is STOP
  after a reset, CSR1 keeps a value).

The card has no address PROM. The station address is
`02:43:4d:4d:43:01` (`le1`: `...:02`), the locally administered address the monitor's
network boot uses as well; with more than one machine on a network
give each its own:

```
ifconfig le0 link 02:43:4d:4d:43:02 active
ifconfig le0 inet 192.168.1.68/24
route add default 192.168.1.1
```

**At boot** `/etc/rc.net` configures the network in the background,
from the files a full NetBSD uses: `/etc/ifconfig.le0` (a line of
`ifconfig` arguments per line), `/etc/mygate` (default router) and
`/etc/myname`; `/etc/resolv.conf` is the resolver's. An interface
whose card is not fitted is skipped. The image's `ifconfig.le0` has
only comments, so nothing is configured as built: the root file
system is read-only, so put your lines into
`distrib/cmmc68/common/ifconfig.le0` (or your own files through
`rootfs/list.local`) and build the image again. There is no DHCP
client (it would need bpf). `arp` is in the root file system.

**Copies by the DMA card.** If `dmac0` works, the frames are copied
between the window and the mbufs by the MC68450, memory to memory, a
word in two bus cycles (channel 2 in the stock configuration, since
channel 1 is the SCSI card's; `le` flags `0x30` is the
channel, `0x02` turns it off; two cards share the channel, since a
copy is over before the driver goes on). This needs no cable: the card's own
DMA port is not used. Pieces that are short (under 128 bytes), odd,
or across a page are copied by the CPU, and a block is at most 512
bytes, because nothing else gets the bus while the MC68450 has it:
0.4 ms, where a serial port at 38400 bit/s has room for 0.8 ms of
input. At attach the driver has the DMA card copy a pattern into the
packet memory and back, and goes without it if that fails, as it
does after any failed copy.

It makes no measurable difference: 1 MB over TCP takes 13.0 to
13.9 s in and 23.9 to 24.1 s out with it, 13.0 to 14.0 s and 24.2 to
24.6 s without (emulator at the machine's speed, `nc` to and from
`/dev/null` and `/dev/zero`). A profile says why: the kernel is busy
all the time, but all of `memcpy` is 6% of it; the rest is spread
over TCP, IP, the socket layer, the scheduler and the locks, about
100,000 cycles a frame. (The emulator charges the DMA card 12
clocks for a word moved to or from the window.)

## Clock and Performance

The scheduler is NetBSD's 4BSD one. Its round among equal processes is
`hz / 10` ticks, 100 ms at any `hz`, and a process is asked to yield
at its second, so one that computes keeps the processor for 100 to
200 ms when others wait; that is in `sys/kern/sched_4bsd.c`, not a
setting of the port. A trial kernel with the M2 scheduler (`no options
SCHED_4BSD`, `options SCHED_M2`, `HZ=100`, `TC_TICK=10`), whose time slices are sysctls (`kern.sched.mints` 20 ms and
`kern.sched.maxts` 150 ms as it comes), was built and measured on
2027-01-02. M2 refuses less than 100 Hz, so its clock was 100 Hz, and
the shell workloads of `perf.py system` took 2 to 4.5 % longer on it.
The trial went against it: in the GUS
project's four-user typing test (128 runs a setting, 2027-01-02) the
95th percentile of a key fell from 145 to 133 ms at best
(`maxts=100`), but a session typing while another computed without
pause waited 4.2 to 4.9 s where it waits 1.6 s with 4BSD (longest key
14 to 16 s against 3.7 s), an answer every 4 s took 157 ms against
69, and the kernel's share at rest rose from 8.4 to 11 %. The trial
changed scheduler and clock rate together; they were not separated.

The clock is the PI/T card's timer when that card is fitted, and the
counter/timer of the first serial card's MC68681 when it is not
(`cpu_initclocks()` in `clock.c`; "Without the PI/T card" below).

The PI/T interrupts at `hz`, 50 by default (`options HZ` in the
config; `PIT_PRELOAD(hz)` in `pitreg.h`, one less than the count per
tick because the counter takes a count to reload). The timer control
register is 0xA1: bits 7-5 = 101 make TOUT the interrupt request and
PC7 the acknowledge input for a vectored interrupt. Without them the
timer runs but never interrupts.

The same counter is the timecounter (`pit`, 250 kHz), so the time of
day, `clock_gettime()` and process run times have 4 us resolution:
`pit_get_timecount()` adds the counter's position in the current tick
to the ticks counted so far, and uses the zero detect bit to tell
whether a tick is still waiting to be counted. That holds while the
tick interrupt is kept waiting for up to a whole tick. A line of
console output from the kernel can keep it waiting longer (it is sent
with interrupts off, at 0.26 ms a character: 78 characters are a
tick, and `cd0 at scsibus0 ...` is 80). The interrupt is then one
for two reloads of the counter and `hardclock()` loses a tick, but
the time does not: a count that would be behind the last one given
out has a tick added to it for good. Without that the kernel said
`timecounter went backwards` and `negative runtime` in a boot with a
CD-ROM or tape drive. Sleeps and timeouts
(`nanosleep`, `select`, `poll`, callouts) are still counted in ticks,
20 ms. Reading the counter adds about 500 cycles to each time read.

**Without the PI/T card** `duart0` gives the tick (`duart_clock_start()`
in `duart.c`): its counter/timer in timer mode from the 3.6864 MHz
crystal divided by 16, preload 2304, which is 50 Hz exactly. The boot
says so:

```
clock: no PI/T, 50 Hz from duart0's timer; time of day in 20 ms steps
```

What is different on that machine:

- **The time of day moves a tick at a time** (timecounter `duart`,
  20 ms). The chip's counter cannot be used for more: it runs down
  twice in a tick, once for each half of the square wave, and nothing
  that can be read says which half it is in.
- **The tick is at the serial card's interrupt level**, 5, which is
  the level `IPL_VM` masks; the PI/T's is 6. Whatever keeps level 5
  off for longer than a tick loses ticks, and with them time. One
  thing does: the SCSI driver moving data by the CPU (no DMA card),
  16 KB in ten ticks. Its loops therefore look at the timer every 256
  bytes on this machine (`duart_clock_poll()`) and count the ticks that
  came due, for the time of day; `hardclock()` does not hear of them,
  so time-outs and the scheduler's clock stand still for the length of
  such a transfer. The look costs about a tenth of the rate (55 KB/s
  against 64 KB/s for 16 KB reads in the emulator); the machine with
  a PI/T does not pay it.
- `tctest.c` does not pass: it asks for steps far shorter than a tick.

Everything else is the same; the device tests pass on the emulator
with `-pit none` (`test/README.md`). The cost of a tick is the same
within the suite's resolution (`clock_tick` 15,519 against 15,588).

The timecounter update (`tc_windup()`, ~6K cycles) runs every fifth
tick (`options TC_TICK=5`). The precise time does not depend on it;
only the cached time that file timestamps and `time_second` use is up
to 100 ms old instead of 20.

At 8 MHz the clock tick is the main fixed cost: ~12K cycles (1.5 ms)
in the MI timecounter, callout and scheduler code, 7.5% of the CPU at
50 Hz. About 3K of that are the protocol timers (`pffasttimo`,
`pfslowtimo`: seven soft interrupts a second, each two context
switches).

The table is the history up to 50 Hz, from the emulator's cycle
profiler: idle is `sleep 10` at the shell, and "work" is the CPU time
of a fixed command mix with the idle overhead subtracted.

| Kernel | Idle CPU | Work |
|--------|----------|------|
| 100 Hz, generic C paths (before) | 28.9% | 15.7 s |
| 100 Hz, 68010 `__muldi3` only | 22.6% | 15.8 s |
| 100 Hz, + mutex stubs | 19.8% | 14.3 s |
| 50 Hz, + mutex stubs (current) | 12.6% | 14.2 s |

`sys/arch/cmmc68/test/PERFORMANCE.md` describes a cycle-based
performance suite (`perftest.c`, `perf.py`) with a baseline and history
table. Run it after any change that might affect speed. Its history
table has the tick cost of every later kernel.

Four port files provide the fast paths. None changes shared code:
- `cmmc68/mutex_stubs.s`: mutex and reader/writer lock fast paths. The
  shared m68k stubs need `casl`, which the 68010 lacks, so the port
  masks interrupts instead (it is uniprocessor). There are no shared
  reader/writer stubs at all: without these every `rw_enter()` and
  `rw_exit()` is the full C function with a compare-and-swap made of a
  restartable sequence, and a page fault takes four of them.
- `cmmc68/muldi3_68010.s`: a 68010 `__muldi3`, linked ahead of libkern's
  generic C version.
- `cmmc68/udivdi3_68010.s`: a 68010 `__udivdi3` for divisors that fit in
  32 bits (3.4K cycles instead of 21K; `tc_windup()` divides once a
  second). Anything else goes to libkern's C code.
- `cmmc68/atomic_68010.s`: the `atomic_*` operations as one
  read-modify-write instruction, or a few with interrupts masked, in
  place of libkern's loop around `atomic_cas_32()` (about 50 cycles
  for an increment instead of 200).

The kernel is built `-Os`, which keeps it small in MRAM. Forty-seven
files are built `-O2` instead (`HOT_CFILES` in `conf/Makefile.cmmc68`,
and `radixtree.c` of libkern). The first seventeen are the page fault
path (`uvm_fault.c`, the page allocator, anons and amaps, the map,
`pmap.c`), the locks, the pool allocator and the clock tick, for 28 KB
of kernel text. The other thirty are the C files with half a percent or
more of the kernel's instructions in a profile of the system workloads
of `test/perf.py` (name lookup and the name cache, vnode operations and
locks, file system transactions, page cache, system call and trap entry,
`kauth`, `sysctl`, the tty and the DUART), for another 53 KB. The whole
kernel at `-O2` was measured as well: it is 373 KB larger, does not fit
its slot in MRAM, and is slower than this list on fifteen of sixteen
metrics ("Which files are built for speed" in `test/PERFORMANCE.md`). Together with the lock fast paths
and the `memset` and block copy described under
[Changes to Shared NetBSD Code](#changes-to-shared-netbsd-code), a
zero-fill page fault went from 73,700 cycles to 48,600 and
`fork`/`exit`/`wait` from 541,000 to 466,000 (2026-12-29, the history
table in `test/PERFORMANCE.md`).

## Floating Point

The 68010 has no coprocessor interface, so the FPU card's MC68881 or MC68882
("the 68882" below) is a
memory-mapped peripheral: its interface registers sit alone in the
4 KB page of the card's slot (0xFD6000 as the card comes; found by
its identifier), which a process sees at 0xFFF000, the page above
its address space. Programs do not trap to use it. libfp882
(`sys/arch/cmmc68/fp882`, with its own README) replaces the soft-float
arithmetic and the common libm functions with routines that write
commands and operands straight to those registers from user mode. The
compiler and the soft-float ABI are unchanged.

The kernel (`cmmc68/fpu_periph.c`) keeps processes apart:

- The card's page is in the kernel's I/O space. A process has it at
  0xFFF000 (`CMMC68_FPU_UVA`; libfp882 is built for that address when
  the compiler is NetBSD's), and only in the context of the LWP that
  owns the 68882.
- Any other LWP that touches the page takes a bus error. The handler
  saves the owner's state into its PCB, resets the 68882, loads the
  new LWP's state, moves the mapping and reruns the access. Nothing
  is done on a context switch, so only FPU users pay, and only when
  the owner changes (about 8,100 cycles).
- State is saved and restored through the interface registers, as a
  68020 executes `fsave`, `fmovem` and `frestore`. The state frame
  holds an instruction in progress, so a program preempted in the
  middle of an exchange with the 68882 resumes where it stopped.
- A new process starts with a reset 68882 and the FPCR set to round
  results to double (what libfp882 needs for IEEE results). `fork`
  copies the state, `exec` resets it, and a signal handler runs with an
  idle 68882 while the interrupted state waits in the signal context.
- LWPs that share an address space share an MMU context, so
  `pmap_activate()` closes the page when it switches to one that is
  not the owner.

Signal delivery to an LWP with FPU state costs a save, and a change of
owner if it is not the owner. The handler gets the 68882 with the
idle state frame taken at attach.

Measured in the emulator, a double add costs 457 cycles against 1,482
in soft-float, and `sin` 438 against 93,841; see "MC68881/MC68882
library" in `sys/arch/cmmc68/test/PERFORMANCE.md`. `dmesg` shows which
chip was found (`fpu0: MC68881` or `MC68882`, told apart by the size
of the idle state frame).

The kernel never computes with the FPU. Without the card, `fpu0` does
not attach and a program linked with libfp882 gets SIGBUS at its first
floating-point operation.

Not done: `ptrace` and core dumps see the FPU state as of the last
save, not the live registers.

## Sound Card

The NES sound card (an FPGA bridging the bus to a 2A03, FDS and VRC6,
with 512 KB of SRAM for the 6502) is one page, found by its identifier
(0xFD7000 as the card comes). It is a
chiptune player that one program drives directly, so the kernel does
not model it: `snd0` (`cmmc68/snd.c`) attaches if the card answers, and
`/dev/snd0` (major 15, mode 600) can be mapped with `mmap(2)`, one page
at offset 0, read/write, `MAP_SHARED`. The program then has the 2 KB
SRAM window and the registers at the offsets they have on the bus.

- There is no read, write or ioctl, and no exclusive open: two programs
  that map it at once share the card with no arbitration.
- The 6502 is left as it is on open and close, so a tune keeps playing
  after its loader has exited.
- Without the card, `snd0` does not attach and `open` fails with ENXIO.

The card's loader and test program is `examples/sound_test` in the
hardware repository. `make -f Makefile.netbsd` there builds it as a
static NetBSD program that maps `/dev/snd0` and loads NSFs from files
(`sound_test song.nsf`, or menu item 7). To put it and some songs into
the default root, list them in `distrib/cmmc68/rootfs/list.local`: the
rootfs Makefile adds that file to its lists if it exists. It has the
format of `list`, is not in the repository, and its paths are as the
build container sees them, for example:

```
COPY	/usr/obj/extra/sound_test	usr/bin/sound_test	555
COPY	/usr/obj/extra/song.nsf		root/song.nsf
```

The root image has about 2.7 MB free. Checked in the emulator with a
register and SRAM model of the card only: the driver, the mapping, the
program's register and SRAM tests, and an NSF loaded from a file and
compared with the model's SRAM. Nothing here has run on the real card.

## Floppy Disks

The floppy controller card (`hw/Floppy` and `docs/FLOPPY.md` in the
hardware repository, revision F) is a WD2793 with up to
four 8" drives, found by its identifier (0xFD5000 as the card comes). `fdc0` (`cmmc68/fdc.c`) attaches if the card answers,
and `fd0` and `fd1` if a drive answers a restore with TRACK 00; a
drive that is not there costs 0.4 s of boot. The interrupt is level 3,
vector 0x54.

```
fdc0 at mainbus0: WD2793 floppy disk controller
fdc0: data by DMA, channel 0
fd0 at fdc0 drive 0: 8" floppy disk drive, 3 ms steps, head load 50 ms after drive select
```

The partition letter of the device is the disk's format. There are no
disklabels on the disks, and every partition is the whole disk.

| Partition | Format | Size | `fdformat -t` |
|---|---|---|---|
| `a`, `c` | what the disk has (found when the drive is opened) | | |
| `b` | 8 x 1024, MFM, 2 sides | 1232 KB | `1024` |
| `d` | 15 x 512, MFM, 2 sides | 1155 KB | `512` |
| `e` | 26 x 256, MFM, 2 sides | 1001 KB | `256` |
| `f` | 26 x 256, MFM, 1 side | 500 KB | `ssdd` |
| `g` | 26 x 128, FM, 1 side (IBM 3740) | 250 KB | `3740` |
| `h` | 15 x 512, MFM, 2 sides, 80 cylinders (5.25" drive) | 1200 KB | `1200k` |

All have 77 cylinders but the last. `/dev` has `fd0a`, `fd0c`, `fd1a`,
`fd1c` and their raw devices (block major 4, character major 16, minor
unit * 8 + partition); the others are a `mknod /dev/rfd0b c 16 1` away.
A disk with no format that the driver can find opens as `d`, so a new
disk becomes a 15 x 512 one:

```sh
fdformat -f /dev/rfd0a            # formats and verifies, 4 minutes
fdformat -t 1024 -f /dev/rfd0a    # or another format
newfs /dev/rfd0a                  # about 1 MB for files
mount /dev/fd0a /mnt
```

While one partition of a drive is open the others of a different
format are busy. A disk must not be changed while it is mounted or
open: the driver does not look at the drive's DISK CHANGE line.
MS-DOS and CP/M file systems are not in the kernel.

**Head load.** The card leaves head load timing to software. The
driver keeps the WD2793's HLT input (CTRL bit 7) set and waits the
drive's head load time itself, 50 ms unless the configuration says
otherwise, before the first read or write after the head came down:
after selecting the drive or, for a drive strapped to load its head
from the HEAD LOAD line (`flags 0x04`), after the WD2793 raised HLD
(STATUS bit 1). A seek runs during the wait. A change of side waits
100 us, and after a write neither the side nor the selection changes
for 600 us. The drive is deselected after 2 s without work. The `fd`
flags in the kernel configuration:

| Flags | Meaning |
|---|---|
| `0x03` | step rate: 0 to 3 for 3, 6, 10, 15 ms |
| `0x04` | the drive loads its head from HEAD LOAD (pin 18), not from DRIVE SELECT |
| `0xff00` | head load time in ms; 0 means 50 |

The `fdc` flags:

| Flags | Meaning |
|---|---|
| `0x01` | jumper J9 is set 2-3: the driver drives LOW CURRENT (from track 44 for writes, track 60 for reads) |
| `0x02` | do not use the DMA card |
| `0x30` | the port of the DMA card that the DMA link J10 is cabled to, 0 to 3 |

**Data transfer by DMA.** If `dmac0` works and its channel is free,
the card says `data by DMA` when it attaches. Both directions are
single-address transfers, one bus cycle a byte (card revision F). A
disk read has MODE bit DMARD, set after the command is written and
cleared before the CPU touches the WD2793 again; the WD2793 cannot
report a lost byte then, the channel's count does. In a disk write
the card holds the MC68450's cycle with its READY until the WD2793
has taken the byte. (A write needs memory cards that drive one byte
lane in a byte read, `hw/TODO.md` SYS-8; until 2027-01-01 it was dual
address, two cycles through the data register.) For a read, write or
format the driver starts the channel on the card's buffer (which is
one piece of physical memory for that), sets MODE DMAEN, gives the
WD2793 its command and sleeps; the MC68450 answers each data request
with a byte to or from the data register, and interrupts stay on. The
channel is started before the command is given, because a write asks
for its first byte at once and a request to a channel that is not
active is lost.

All the sectors a request has on one track go in one command, Read or
Write Sector with the m flag, in the order they are on the disk. The
WD2793 would go on with the next sector, so the channel's interrupt
for the last byte ends the command with a Force Interrupt: 64 us
later for a read and 128 us for a write (twice that in single
density), when the WD2793 is through with the last sector's CRC, and
before the next sector's data, about a millisecond after that. If
the interrupt is held off for longer the command ends with "lost
data" and the driver does the sectors again one command each, as it
does after any other error, so that the retries and messages are
those of one sector. In the emulator that happens to about one
command in five hundred; whatever interrupts at the DMA card's level
or above (level 2 as it comes: the serial ports, the floppy card, the
clock) adds to the delay, so a higher level for the card makes it
rarer. A full track takes one turn of the disk
once its first sector comes by; the raw device reads and writes
23 KB/s (10 KB/s in single density), against 12 to 15 KB/s and
7 KB/s without DMA.

If the WD2793 reports lost data twice running while the channel has
moved nothing, the requests do not reach the MC68450 (J10 not cabled,
or to another port than the flags say): the driver says so and goes
on with programmed I/O.

**Data transfer without DMA** is by the CPU, with interrupts off for one sector at
a time (at most 19 ms, less than a clock tick), through the card's
synchronous data port. A read or write of a whole track takes about
three turns of the disk; the raw device reads 13 KB/s. Where the
WD2793 pauses for more than the port's 20 us (the first byte of a
command, the second byte written, and the byte after each CRC of a
track being formatted, which FLOPPY.md does not mention), the driver
tries the port again until the access gets through. The time between
two tries, 8 us, is the longest a data request can wait, against the
11.5 us the WD2793 allows for a write: that loop is in assembly so
that it stays so. Formatting keeps interrupts off for a whole track.

Checked in the emulator (`sys/arch/cmmc68/test/fdtest.py`), with and
without the DMA card: the model there has the disk's rotation, the
WD2793's data request timing and lost data, the synchronous port, the
DMA link, and the head load, side change and write recovery times the
driver has to keep. Nothing here has run on the real card or with a
real drive.

## SCSI

`esp0` (`cmmc68/esp.c`) is the SCSI card (`docs/SCSI.md` in the
hardware repository, revision C): an NCR 53C90A on a single-ended
SCSI-2 bus, the card being ID 7. mainbus finds the card by its
identifier (7) in any 4 KB slot. The driver proper is NetBSD's
machine-independent one for this family of chips
(`sys/dev/ic/ncr53c9x.c`, which calls the 53C90A an "ESP100A"), as on
the Sun, NeXT and Macintosh ports: selection with ATN, disconnection
and reselection, synchronous transfers (up to 4 MB/s with the card's
20 MHz oscillator), parity, request sense after a check condition,
time-outs with abort and bus reset. No tagged queueing: the 53C90A
cannot send the tag with the selection. `esp.c` is what knows this
card:

- **Registers**: 53C90A register n at offset 2n + 1, and the card's
  CTRL/STATUS (0x41) and VECTOR (0x43). RUN in CTRL takes the chip out
  of reset; STATUS shows the chip's interrupt and DREQ without a read
  of the chip's own registers, whose reads have side effects.
- **Interrupt**: level 3, vector 0x6a.
- **Data by the DMA card** when `dmac0` works and its port 1 is free
  (the card's J10 is cabled there; `flags 0x02` and bits 4-5 name
  another). Both directions are single-address transfers, one bus
  cycle a byte. (Data out needs memory cards that drive one byte lane
  in a byte read, `hw/TODO.md` SYS-8; until 2027-01-01 it was dual
  address through the card's port at 0x21, two cycles a byte.) A
  buffer whose pages
  are not adjacent in memory goes as a table of blocks (array
  chaining), 16 at most. The 53C90A counts the bytes itself and its
  interrupt ends the transfer; the MC68450's own "block done" is
  ignored.
- A DMA card that does not answer the card's request (J10 not cabled
  to the port, or come off since) is noticed without a command
  failing: the driver says `esp0: DMA channel 1 does not get this
  card's requests`, finishes the transfer by the CPU from where the
  DMA card stopped, and moves all data by the CPU until the next
  boot. It looks as each transfer starts (a working DMA card takes
  the bus within a few clocks of the request), and again every two
  seconds while a transfer lasts, for a request that came later. Not
  covered: a link whose request arrives and whose acknowledge does
  not (the data would be wrong, not missing).
- **Data by the CPU** without a DMA card, or with `flags 0x01`: a
  byte at a time through the port at 0x21 when STATUS shows DREQ,
  until STATUS shows the interrupt. This is done where the chip
  driver starts the transfer, with disk interrupts off.
- The Ethernet cards' copies moved from DMA port 1 to port 2
  (`le* ... flags 0x20`): port 1 is the SCSI card's.

`sd` (disks), `cd` (CD-ROM drives, with the ISO 9660 file system) and
`st` (tapes) are the stock drivers. A tape record is 16 KB at most
(`MAXPHYS`): `tar`'s and `dump`'s default of 10 KB is fine, a tape
written elsewhere in 32 KB or 64 KB records cannot be read. Disks have a NetBSD disklabel in
sector 2 (`cmmc68/disksubr.c`; `<machine/disklabel.h>`), partition `c`
is the whole disk, and a disk without a label is that partition alone.
Device nodes in the image: `sd0` and `sd1` (`a`, `c`, and `b` of
`sd0`), `cd0a`, `rst0`/`nrst0`, `scsibus0`; the rootfs has
`disklabel`, `newfs`, `fsck_ffs`, `swapctl`, `scsictl`, `mount_cd9660`,
`eject`, `mt`, `pax` (`tar`, `cpio`), `dump` and `restore`.

With the root in MRAM a disk is for data and swap (the root on a disk
is "Root on a SCSI disk" above):

```
disklabel -i -r sd0             # or -R -r sd0 <file>
newfs /dev/rsd0a && mount /dev/sd0a /mnt
swapctl -a /dev/sd0b
mount -t cd9660 -r /dev/cd0a /mnt
```

Measured in the emulator, whose devices answer at once (so this is
the machine's own cost): a command costs about 20 ms of CPU time
whatever it moves, and `MAXPHYS` is 16 KB, so the raw disk reads at
about 300 KB/s and writes at about 240 KB/s in 16 KB pieces. The
kernel grew by 103 KB (53C90A driver, SCSI layer, `sd`, `st`, `cd`,
ISO 9660).

One change to the shared chip driver: at the end of its interrupt
routine it waits a few microseconds for the next interrupt by reading
the clock twice (`microtime()`); `NCR53C9X_POLL_COUNT` (set in the
config's `CPPFLAGS`) looks at the interrupt line that many times
instead.

`test/scsitest.py` tests all of this in the emulator; see
`test/README.md`. `/usr/bin/iobench` in the root image measures the
rate and the CPU's share of a transfer on any raw device or over TCP;
`test/PERFORMANCE.md` ("Device data with and without the DMA card")
has the figures from the emulator and how to take them on a real
machine.

## DMA

The DMA controller card (`docs/DMA.md` in the hardware repository,
revision J; the driver also runs revision C, the card without the
page map) is an MC68450 at 0xFD4000 with four channels. `dmac0`
(`cmmc68/dmac.c`, a port of the x68k port's `intio_dmac.c`) attaches
if the chip answers, and then tries it: channel 0 copies sixteen
words from one place in memory to another, as a chain of two blocks.

```
dmac0 at mainbus0: MC68450 DMA controller, 4 channels, page map
```

With the CPU card as it is drawn no bus grant reaches the backplane
(DMA.md section 2), and a channel that is started then waits for
ever. The test finds that, and wrong data too; `dmac0` then says so
and gives no channel to anybody:

```
dmac0: a channel that is started does nothing: no bus grant?  Not used
```

The interrupt is level 2 as the card's jumpers J4 and J5 come (they
allow 2 to 5); the kernel only looks at the vector, and the two
drivers lock at `IPL_BIO`, which is above all of those. Each channel has
two vectors, 0x60 + channel for the end of a transfer and 0x64 +
channel for an error, which the driver puts into NIVR and EIVR.

A driver uses the card through `<machine/dmacvar.h>`, which is the
x68k interface:

| Function | Use |
|---|---|
| `dmac_alloc_channel(ch, name, normal, arg, error, arg, dcr, ocr)` | take a channel, with the device's kind of request and operand size and the two interrupt handlers; NULL if there is no working card or the channel is taken |
| `dmac_prepare_xfer(chan, dmat, map, dir, scr, dar)` | a transfer between a loaded `bus_dma(9)` map and a device address |
| `dmac_start_xfer(dmac, xf)`, `dmac_start_xfer_offset(dmac, xf, offset, size)` | start it, all of the map or a part |
| `dmac_abort_xfer(dmac, xf)` | stop it; returns what was not moved |
| `dmac_xfer_active(xf)` | whether the channel is still at it |
| `dmac_free_channel(chan)` | give the channel back |

The maps come from `cmmc68_bus_dma_tag`, which is the shared m68k
`bus_dma` (`m68k/m68k/bus_dma.c`): a map's segments hold physical
addresses, and `dmac.c` turns them into what the MC68450 is given.

**The page map** (DMA.md sections 5 and 6). On the card of revision I
and later the MC68450's 16 MB is a space of its own: 4096 pages, each
pointed by the card's table at any page of the 256 MB of physical
memory, and each with a flag word for every function code that says
whether a cycle is refused (DENY) or a write is (WP). The table and
the flags hold anything after power-up. The driver's layout is the
one DMA.md suggests:

| DMA pages | Use |
|---|---|
| 0x000-0x0FF | a window of 64 pages (256 KB) for each channel |
| 0x100-0xEFF | not used: every cycle refused |
| 0xF00-0xFFF | mapped to itself: device registers and the Ethernet cards' memory keep their addresses |

- **At attach** every entry and all eight flag words of each are
  written (36,864 writes): DENY everywhere, then the last megabyte
  opened for function code 5.
- **A transfer** has its pages written into the channel's window one
  after the other and goes to the MC68450 as one block at the window's
  address, wherever the pages are in memory: no array chain, no
  memory that has to be below 16 MB. A window has two halves, so the
  block that follows one in progress (continue mode) has room. A
  transfer out of memory opens its pages to reads only.
- **When the transfer is over**, done, failed or aborted, its pages
  are closed again, so that a channel programmed wrongly later cannot
  reach the buffer. This costs about 3% of the rate of 16 KB SCSI
  reads (255 KB/s against 263 KB/s in the emulator).
- **`dmac_copy()`** (the Ethernet driver) reaches the card's memory
  through the last megabyte and the mbuf through one page of its
  channel's window, which stays as it was left: a run of copies to one
  page writes the map once.
- An entry and its flags are written with interrupts off: the index
  register is shared.
- All channels use function code 5. DMA.md opens the last megabyte
  for codes 4 to 6 and suggests a code for each owner; here the kernel
  is the only owner, so codes 4 and 6 are refused as well.

A card without the map (revision C) answers at the same address with
the same identifier; the driver writes two entries and reads them
back to tell. There the MC68450 gets the physical addresses
themselves, 24 bits, and a buffer whose pages are not adjacent is an
array chain, the table for which the driver keeps for each channel
(16 segments).


## Key Port Files

```
sys/arch/cmmc68/
  include/
    cmmc68_mem.h      Single source of layout/console/boot constants
    vmparam.h         VA layout, USRSTACK, MAXSSIZ, mmap gap
    param.h           PAGE_SIZE, MAXPHYS, kernel VA budget (NKMEMPAGES)
    pmap.h            pmap + vm_page_md (PV list, ref/mod attrs)
    mmu.h             MMU registers and PTE bits
    duartreg.h        MC68681 registers and baud table
    fdcreg.h          Floppy card and WD2793 registers
    lereg.h           Ethernet card: window, CTRL/STATUS/VECTOR
    espreg.h          SCSI card: 53C90A register offsets, CTRL/STATUS/VECTOR
    dmacvar.h         DMA card: the interface for drivers
  cmmc68/
    locore.s          Reset entry, bootloader handoff, 68010 bus error stub,
                      interrupt stub (traps, rei, context switch and copyin/out
                      are the shared m68k ones)
    pmap.c            Context-based pmap (see above)
    machdep.c         cpu_startup, consinit, machine_reboot (via monitor)
    genassym.cf       Additions to the shared m68k genassym.cf
    intr.c            Vectored interrupt dispatch
    duart.c           MC68681: console + tty driver, one unit per card;
                      the system clock when there is no PI/T
    pit.c             MC68230 PI/T: system clock at hz, timecounter
    clock.c           cpu_initclocks() (PI/T or MC68681), delay(),
                      boot-time entropy seed
    mainbus.c         Finds the cards by their identifiers, attaches via
                      config_search
    fpu_periph.c      MC68881/2 as a peripheral: per-LWP state, lazy ownership
    snd.c             NES sound card: mmap of its register page (/dev/snd0)
    fdc.c             Floppy card (WD2793) and 8" drives: fdc0, fd0...
    dmac.c            DMA card (MC68450): dmac0, channels for other drivers,
                      memory-to-memory copies
    if_le.c           Ethernet card (Am7990): le0, front end of dev/ic/am7990.c
    esp.c             SCSI card (53C90A): esp0, front end of dev/ic/ncr53c9x.c
    disksubr.c        Disk labels (sd)
    mutex_stubs.s     68010 mutex and rwlock fast paths
    muldi3_68010.s    68010 __muldi3 for the kernel (timecounter math)
    udivdi3_68010.s   68010 __udivdi3 for the kernel (64 / 32 bits)
    atomic_68010.s    68010 atomic_* operations (uniprocessor)
  conf/
    CMMC68            Kernel config
    kern.ldscript     Kernel link (text at 0x010000, data page aligned,
                      .eh_frame discarded)
  fp882/              libfp882: user-mode MC68881/2 library (bare metal and
                      NetBSD), self-test and bare-metal example
  stand/
    boot/boot.S       MRAM bootloader (cpp'd, includes cmmc68_mem.h)
    mkmram.py         MRAM image builder
    mkdisk.py         SCSI disk image builder (boot image, label, root, swap)
  test/               Kernel self-tests, device and load tests against the
                      emulator, performance suite (README.md, PERFORMANCE.md)
distrib/cmmc68/initrd/, distrib/cmmc68/rootfs/
    Makefile, list, mtree.cmmc68 (rootfs: list.extra for the programs
    of extra/, optional list.local)
distrib/cmmc68/extra/
    fetch.sh          Downloads and checks the source of lrzsz
    lrz/, lsz/, lrzsz/  Build rz and sz for the crunchbin
distrib/cmmc68/pppd/  pppd without OpenSSL and libpcap
distrib/cmmc68/rcinit/  What /etc/rc does at boot, as one program
distrib/cmmc68/common/rc.test  The rootfs integrity test of a test boot
distrib/cmmc68/common/
    etc.rc, gettytab, master.passwd, remote, ppp.options, floppytab, ...
etc/etc.cmmc68/ttys   Console getty (std.38400)
```

## Shared m68k Code on Trunk

Between January and December 2026 upstream moved much of what every
m68k port used to carry into `sys/arch/m68k`, much of it for 68010
machines. The port uses it:

- **Traps and interrupts.** `trap()` (`m68k_trap.c`), `trap_subr.s`
  (the trap stubs, `rei`/`rte_ast`, `buserr_common`), `switch_subr.s`
  and `vectors.c` are all shared now. The port's `trap.c` and most of
  `locore.s` are gone. ASTs are per-LWP (`l_md.md_astpending`); the port's
  interrupt stub uses `INTERRUPT_ENTER`/`INTERRUPT_EXIT`, which also keep
  `ci_idepth` for `cpu_intr_p()`.
- **`cpu_info`.** `locore.s` includes `m68k/m68k/locore_data.s`, which puts
  `cpu_info_primary` and `tmpstk` in the first page of `.data`; `curlwp` is
  `cpuinfo.ci_curlwp`, and `mutex_stubs.s` reads it from there.
- **genassym.** The shared `m68k/m68k/genassym.cf` plus a short
  `cmmc68/genassym.cf` of port additions (`GENASSYM_EXTRAS`).
- **Startup and reboot.** `cpu_startup()` ends with `cpu_startup_common()`
  (FPU, model, `phys_map`; the banner is the port's own); reboot is `cpu_reboot_common()`,
  which syncs, runs shutdown hooks and calls the port's `machine_reboot()`
  (the monitor trampoline) or `machine_halt()`.
- **Defaults.** `UPAGES`, `MAXEXEC` (1) and the 32 UBC windows come
  from the 68010 section of `<m68k/param.h>`. The port sets its own
  kmem arena size before including it.
- **MMU option.** `M68K_MMU_CMMC68` implies `M68K_MMU_CUSTOM`.
- **No `__HAVE_M68K_BROKEN_RMC`.** Every shared test of it now also tests
  `__mc68010__`, so the port no longer defines it (the kernel code is
  unchanged).
- **`PAGE_SIZE`** is `(1 << PGSHIFT)`. `<m68k/param.h>` no longer defines
  `NBPG` for `_MODULE` builds, which broke the module build when
  `PAGE_SIZE` was `NBPG`.

Two places differ from what an upstream 68010 port would do:

- **`M68010` is passed with `CPPFLAGS`, not `options M68010`.** The
  option also builds `arch/m68k/m68k/buserr_10.s`, which finds out whether
  a bus error was an MMU fault by reading the MMU's bus error register;
  it knows only the Sun-2 and Phaethon 1 MMUs and stops with `#error`
  otherwise. The CMMC68 MMU has no such register, so `locore.s` has its
  own `buserr10`: a bus error at or above the I/O window (`0xF00000`) is
  a real bus error, anything else is an MMU fault (`T_MMUFLT`). The
  upstream-style alternative is a few lines in `buserr_10.s`.
- **The SSW passed to `trap()` has DF cleared on writes.** DF (Data
  Fetch) tells software it may complete a faulted read by filling the
  data input buffer; it is undefined on writes, where RW alone says what
  the cycle was. The shared `WRFAULT()` (like sun2's since 2001) still
  requires DF=0 for a write, so when DF happens to be set a write fault
  is handled as a read and copy-on-write loops forever. The port's stub
  clears DF on writes before calling `trap()`, so the shared test works
  unmodified.

Still port-local because trunk has no 68010 version: the mutex fast
paths (`mutex_stubs.s`; trunk's 68010 mutexes use the C paths) and
`__muldi3` (`muldi3_68010.s`; the shared `muldi3.S` refuses to build for
the 68010).

## Changes to Shared NetBSD Code

The port should live in `sys/arch/cmmc68`, `distrib/cmmc68` and
`etc/etc.cmmc68`. Every change outside those directories has to be
carried forward on each merge from upstream. This section lists all of
them, relative to the upstream trunk commit the port sits on:

```
git diff 85fb4ec73212 HEAD -- . ':!sys/arch/cmmc68' ':!distrib/cmmc68' ':!etc/etc.cmmc68'
```

Each change is listed with what it does and whether it can go away.

### Needed to add a port

These are the same kind of change any new NetBSD port makes. They are
small and unlikely to conflict.

| File | Change |
|------|--------|
| `build.sh` | `MACHINE=cmmc68 MACHINE_ARCH=m68000` |
| `share/mk/bsd.own.mk` | Adds cmmc68 to `MACHINES.m68000`. (Trunk itself now builds every m68000 machine without PIC or PIE, with the small 2005 jemalloc, and with a trimmed feature set, as the port did.) |
| `tools/headerlist` | cmmc68 `disklabel.h`, `elf_machdep.h` |
| `distrib/sets/lists/base/md.cmmc68`, `distrib/sets/lists/comp/md.cmmc68` | New files: the port's set lists (its headers, `fdformat`, the sysinst catalogs), so that `build.sh distribution` passes `checkflist` |

### Kernel: functional changes

| File | Change | Needed? |
|------|--------|---------|
| `sys/dev/md.c`, `sys/dev/md.h`, `sys/conf/files` | Two new md options, off by default. `MEMORY_DISK_RDONLY`: a fixed image refuses writes with EROFS. `MEMORY_DISK_PHYS`: the fixed image address is physical, and reads go through the MD hook `md_phys_read()`. | **Yes**, by design: the root is read-only in MRAM and costs no KVA. |
| `sys/sys/syslimits.h` | `ARG_MAX` is 64 KB instead of 256 KB when compiling for the 68010 (`__mc68010__`). exec_map is `ARG_MAX` of kernel VA per concurrent exec. | No longer, with 15 MB of kernel VA (it was, with 4 MB: it freed 192 KB). No effect on other CPUs. |
| `sys/uvm/uvm_km.c` | No vmem quantum cache on `kmem_va_arena` when kmem is under 2 MB. Otherwise the qcache imports 64 KB spans, which fragments a small KVA. | **Yes** for now. It changes behavior only for kernels with less than 2 MB of kmem, which this port is. |
| `sys/arch/m68k/m68k/sig_machdep.c` | The FPU part of `cpu_getmcontext()`/`cpu_setmcontext()` is compiled for `__HAVE_M68K_PERIPH_FPU` as well as `M68K_FPCOPROC` (one new macro, `M68K_FPCONTEXT`, replaces the three `#ifdef`s). The port supplies `fpu_save()`/`fpu_restore()`. | **Yes** for the MC68882: signal handlers that use floating point need the interrupted FPU state saved and restored. No effect on other ports. |
| `sys/arch/m68k/m68k/m68k_machdep.c`, `sys/arch/m68k/include/m68k.h` | `__HAVE_CPU_STARTUP_PRINT_BANNER`: a port can print the whole start-up banner itself (`cpu_startup_print_banner()`), next to the two similar hooks already there. | Only for the one-screen boot; without it the copyright and memory lines come back. |
| `sys/kern/kern_entropy.c`, `sys/kern/subr_cprng.c`, `sys/crypto/blake2/blake2s.c` | Under `SELFTEST_ON_REQUEST` (set in the config's `CPPFLAGS`), the three boot-time self-tests run only when the port has set `selftest_requested`, and are named on the console as they run. The bootloader's `[t]est` key sets it. | Optional (speed): the tests take 10.4 s of every boot at 8 MHz. |
| `sys/kern/init_main.c` | `start_init()` always prints `init: starting <path>`; upstream prints `init: trying` only when asked for the path or falling back. | Optional; it covers 6 s of silence before `/etc/rc` can print. |
| `sys/dev/ic/ncr53c9x.c` | `NCR53C9X_POLL_COUNT` (set in the config's `CPPFLAGS`): at the end of the interrupt routine, look at the interrupt line that many times for the next interrupt, in place of a wait timed with two `microtime()` calls. | Optional; `microtime()` is a 64-bit multiplication in software here. Measured: no difference in the emulator, where the next interrupt is always there already. |
| `sys/ufs/ffs/ffs_inode.c` | `ffs_indirtrunc()` passes over the pointers of an indirect block that are not set in a loop of its own and works out the logical block number only for those that are set. | Optional (speed): the loop as it was does 64-bit arithmetic in every pass, 440 cycles each on an MC68010 at `-Os`. A 100 KB file has one indirect block with one pointer set of 2048, and removing the file, or renaming another over it, spent 900,000 cycles there: `unlink` 2,460,000 → 1,620,000, `rename` over it 3,090,000 → 2,340,000. |
| `sys/uvm/uvm_pdaemon.c` | The page daemon frees a file page that is known to be clean by itself (out of the pmaps, `uvm_pagefree()`), as it does a clean anonymous page, instead of calling the pager for it. `UVMPD_FREETARG_SHIFT` (`options UVMPD_FREETARG_SHIFT=0` in the config; 2 without it, as upstream) is how many times the free target a scan frees up to. | Optional (speed): one `pgo_put` call for one clean page went through all of `genfs_putpages()`, about 50,000 cycles a page, and a scan freed pages until there were four times the target: 136 pages here, a second in which nothing else ran. Taking 300 pages of memory with the page cache full: longest wait 1,080 ms → 60 to 140 ms, 4.2 s → 2.9 s in all. |
| `sys/kern/subr_cpu.c` | `cpu_count_sync()` copies the one processor's counts on a kernel without `MULTIPROCESSOR` instead of summing them. | Optional (speed): summing sixty 64-bit counters is 5,300 cycles, and the page daemon asks once for every page it looks at. |
| `sys/kern/kern_entropy.c` | `RND_NO_COLLECT_DEVICES` (`options` in the config): `rnd_attach_source()` attaches every source but those of type unknown (seeds, `/dev/random`) and hardware generators with collection off, as upstream does for network devices. | Optional (speed): a sample per disk transfer meant a Keccak permutation (36 ms) every dozen transfers and, once a minute, gathering them and reseeding every generator (320 ms), for samples that are credited no entropy. 1.8% of kernel time under file system work, 0.07% without. `rndctl -c` turns a source on again. |
| `usr.bin/wall/wall.c` | `wall -n`, which is how `shutdown(8)` sends its message, no longer warns that the sender's terminal has write permission off. | Optional: `getty` leaves a terminal at mode 0600, so every shutdown from the console printed `wall: You have write permission turned off; no reply possible` about a message nobody answers. |
| `sys/kern/kern_physio.c` | `physio()` looks again for a piece that ended short after it has waited for the pieces under way, before it starts the next. | A raw read longer than `MAXPHYS` goes in pieces. From a tape, a record shorter than the first piece ended that piece short, and the next piece was started all the same and read the next record into the same `read()`: `tar` reads 32256 bytes to find a tape's record length, 16 KB is `MAXPHYS` here, and it took two 10 KB records for one of 20 KB and lost its place. With 64 KB of `MAXPHYS` no program asks for more than one piece, which is why other ports don't see it. |
| `sys/kern/kern_tc.c` | `TC_TICK` (set by `options TC_TICK=5` in the config) overrides the number of clock ticks between `tc_windup()` calls, which is otherwise 1 below 1000 Hz. Three lines. | Optional (speed): 5.5K cycles per tick, a quarter of the clock's cost. |
| `sys/kern/sched_4bsd.c` | `sched_tick()` does not ask a process that used up its time slice to yield when there is one CPU and nothing else is runnable; the yield only switched to the same process again. No change with more than one CPU. | Optional (speed). |

### Reverted

These were changed at some point during bring-up and are now back to
upstream:

- `sys/uvm/uvm_page.c`: an old change caused the hang at "MMU BOOT" on
  reboot.
- Leftovers with no functional effect (whitespace, comments, removed
  `DEBUG` printfs, equivalent rewrites): `m68k_syscall.c`,
  `switch_subr.s`, `md_root.c`, `exec_elf.c`, `kern_exec.c`,
  `kern_fork.c`, `kern_lwp.c`, `kern_rwlock.c`, `kern_softint.c`,
  `kern_timeout.c`, `subr_vmem.c`, `vfs_lookup.c`, `vfs_mount.c`,
  `vfs_syscalls.c`, `ufs_lookup.c`, `uvm_fault.c`, and the noise in
  `uvm_km.c`.
- `kern_synch.c` (an m68k header included in MI code) and the old
  `init_main.c` init messages: debugging leftovers.
- `sys/crypto/aes/aes_ccm.c`, `aes/aes_impl.c`, `blake2/blake2s.c` and
  `chacha/chacha_impl.c` had a `NO_CRYPTO_SELFTEST` guard around their
  boot-time known-answer tests. AES is no longer in the kernel (only
  swap encryption used it; `no options VMSWAP_ENCRYPTION`). The
  BLAKE2s test is now under `SELFTEST_ON_REQUEST` with the other two.
- `uvm_physseg.c` added every loaded segment to `physmem`, which would
  double count on any port that sets it. `pmap_bootstrap2()` now sets
  `physmem` itself, to the same value.
- `uvm_bio.c` unmapped the UBC window, and `uvm_pdaemon.c` made an idle
  pagedaemon sleep for a second. Both worked around problems from when
  the bootloader mapped all of kernel VA and KVA ran out; the bootloader
  now leaves dynamic KVA invalid.
- `sys/arch/m68k/m68k/copy.s` left `copyin` and `copyout` out under
  `__HAVE_M68K_MD_COPYINOUT` for the port's own, which used plain
  moves (`pread_4k` 83.1K → 67.0K cycles). The kernel and the process
  no longer share an address space, so the shared `moves` routines
  came back, and the gain with them. It is had again another way
  since 2026-12-29, without a change to `copy.s`: see "The kernel
  reaches a process's memory" above.
- `subr_autoconf.c` skipped the two mountroot config threads. They are
  joined and freed once root is mounted, so the saving was temporary.
- `m68k/include/fcode.h` and `m68k/include/Makefile`: an
  `__ASSEMBLER__` guard and an install of `m68k/fcode.h`. The port's
  `asm.h` is now just `#include <m68k/asm.h>`: the assembly
  gets `FC_*` from the shared genassym, and the C code includes
  `<m68k/fcode.h>` directly.
- `usr.bin/login/common.c` let root log in on any tty missing from
  `/etc/ttys`. Both roots ship `etc/etc.cmmc68/ttys`, where the console
  is `secure`.
- `usr.bin/login/Makefile` left `LOGIN_CAP` out of crunched builds. With
  it back, the crunched binaries are ~10 KB larger and login works the
  same (without `/etc/login.conf` the default class applies).
- The generated `etc/MAKEDEV` and a stray `sys/arch/sun2/conf/CMMC68`
  (both committed on the old branch) were not carried over to trunk.
- `lib/libc/Makefile` (`MKLIBCMIN`) and the `MKPIE` part of
  `bsd.own.mk` were dropped in the move to trunk. `MKLIBCMIN` dated from
  the shared-library experiment; static links pull in only the objects a
  program uses, and trunk builds m68000 with the small 2005 jemalloc.
  Trunk turns off PIC and PIE for m68000 by itself.
- The 68010 mutex stubs and `__muldi3` briefly lived in the shared
  m68k code; they are in port files now (`mutex_stubs.s`,
  `muldi3_68010.s`).

### Userland and build

| File | Change | Needed? |
|------|--------|---------|
| `share/mk/bsd.sys.mk` | m68000: `-fno-asynchronous-unwind-tables -fno-unwind-tables`. Unwind tables add ~15% to every binary, and nothing on the port uses them. Affects sun2 too. | Optional (size). |
| `common/lib/libc/arch/m68k/string/memset.S`, `bcopy.S` (libc and the kernel's libkern: `memset`, `memcpy`, `memmove`, `bcopy`) | For the 68010 only (`__mc68010__`): a block of 256 bytes or more is set or copied 96 bytes a round with `movem` through twelve registers, and `memset` uses the eight-long-word loop below that, which it left to the other CPUs. `memset` went from 22 cycles a long word to about 10, the forward copy from 21 to 19. `test/strtest.c` checks them. Affects sun2 too. | Optional (speed): a zero-fill page fault is 30% of its time in `memset` without it. |
| `.gitignore`, `README.md` | Repo only | n/a |

### Not changed

The toolchain (gcc, binutils) is stock. The 68010 code generation
problems were avoided rather than patched: the userland is static
instead of PIC, and the kernel fast paths that the shared m68k code
builds on `casl` are written in port files.
