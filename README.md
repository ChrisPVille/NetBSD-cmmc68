# NetBSD/cmmc68 Source Tree

NetBSD source tree with the cmmc68 port: a custom MC68010 board with a
24-bit address bus, 8 MB of non-volatile MRAM, 4 MB of SRAM and a custom
page-table MMU with 128 hardware contexts.

Based on NetBSD 11.99.5 (current as of early 2026).

The machine is designed to be freestanding. The kernel, its root file
systems and the bootloader are written to MRAM once and run in place
from there. Nothing is downloaded at boot.

## Building

Build the cross-toolchain first (one-time):

```bash
./build.sh -U -m cmmc68 tools
```

Then use the wrapper script in the parent `netbsd/` directory:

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

`mkmram.py` reads the layout from `cmmc68_mem.h` and the section
boundaries from the kernel ELF. It fills in the bootloader header
(sizes, default root, flags, kernel checksum) and refuses images that
don't fit their slot. Useful options:

- `--default-root initrd|rootfs`
- `--single`
- `--no-checksum`

With the wrapper, pass them through `MKMRAM_FLAGS="..."`.

To run in the emulator: `sim -boot cmmc68-mram.bin -pty`. The console is
on the pty.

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
| 0xFD0000-0xFDFFFF | I/O | MMU (0xFD0001 ctrl, 0xFD2000 PTE window), DUART 0xFD9000, PIT 0xFDC000 |
| 0xFE0000-0xFEFFFF | Monitor ROM | Cold start at 0xFE0200 |
| 0xFF0000-0xFFFFBF | Monitor SRAM | Reboot trampoline |
| 0xFFFFC0-0xFFFFFF | MFP | Monitor's MFP (IRQ7) |

The MRAM image is laid out in slots. Offsets are `MRAM_*` in
`cmmc68_mem.h`:

```
+0x000000  boot      4 KB    header (0x134-0x15B) + PIC bootloader
+0x001000  kernel    1.25 MB netbsd.bin: text+rodata run in place (RO),
                             followed by the .data image
+0x140000  initrd    1.25 MB static crunchbin root (rescue)
+0x280000  rootfs    5 MB    static crunchbin root (default)
+0x780000  free      512 KB  given to UVM as ordinary pages
                             (CMMC68_MRAM_FREE_TO_UVM)
```

Mapping is per page, so any MRAM page can back any VA. Text and the root
images are read-only in MRAM, which is safest while there is no other
storage. Everything writable is in SRAM, apart from the residual MRAM
pages handed to UVM. The only advantage SRAM has over MRAM is extra
capacity, so MRAM is spent on read-mostly data.

## Virtual Address Space

24-bit, 16 MB, 4 KB pages. Every context contains the same kernel half.

```
0x000000 ┌──────────────────────────────────┐
         │ User space (per process)         │ 7 MB  (VM_MAXUSER_ADDRESS)
0x700000 ├──────────────────────────────────┤ ← USRSTACK, VM_MIN_KERNEL_ADDRESS
         │ Kernel dynamic VA (low)          │ 5 MB
0xC00000 ├──────────────────────────────────┤ ← KERNBASE
         │ Kernel image + dynamic VA (high) │ 3 MB
0xF00000 ├──────────────────────────────────┤
         │ I/O, identity mapped, sup. RW    │ 1 MB
0xFFFFFF └──────────────────────────────────┘
```

The root image is not mapped at all. md(4) reads it from MRAM by
physical address (`MEMORY_DISK_PHYS`), a page at a time through a pmap
scratch slot, and refuses writes (`MEMORY_DISK_RDONLY`), so no RAM copy
is made and no kernel VA is spent on it.

### Kernel VA

| VA Range | Backing | Contents |
|----------|---------|----------|
| 0x700000-0xBFFFFF | dynamic | kmem arena, exec/pager maps, UBC, u-areas |
| 0xC00000-0xCE8FFF | MRAM kernel slot | text + rodata (supervisor RO) |
| 0xCE9000-0xD03FFF | SRAM 0x800000- | .data + .bss (supervisor RW) |
| 0xD04000-0xD07FFF | SRAM | lwp0 u-area + msgbuf (`CMMC68_KSTATIC_EXTRA`) |
| 0xD08000-0xEF7FFF | dynamic | as above |
| 0xEF8000-0xEFFFFF | per-context | pmap copy/zero scratch pages |

(Addresses are for the current kernel; `mkmram.py` prints them.)

The kernel map spans 0x700000-0xEF7FFF. `pmap_init` reserves the static
image in it, so UVM allocates around the kernel. About 6.9 MB is
dynamic; at boot the kernel prints the free kernel_map and kmem arena
space. New contexts copy only the kernel PTEs in use (tracked by
high-water marks), not the whole 8 MB.

RAM, not KVA, is now what limits the process count. A process costs
about 9 KB of kmem (proc, lwp, vmspace, map entries, file table,
sigacts) plus an 8 KB u-area; ~125 minimal processes exhaust the 4 MB of
SRAM, after which UVM kills processes ("out of swap"). The budget is in
`include/param.h`. The main knobs:

| Knob | Value |
|------|-------|
| `NKMEMPAGES_MAX_DEFAULT` | 1792 KB (below the 2 MB vmem qcache threshold) |
| `MAXPHYS` / `MAXBSIZE` | 16 KB (FFS blocks > 16 KB can't be mounted) |
| `MAXEXEC` | 1 (256 KB exec_map) |
| `PAGER_MAP_SIZE` | 64 KB |
| `BUFPAGES` | 32 |
| UBC windows | 8 |

`NPROC=100` (in the config) keeps fork returning EAGAIN before RAM runs
out.

### User VA

Programs link at 0x1000; page 0 is an unmapped NULL guard.

```
0x000000  NULL guard (unmapped)
0x001000  text, data, bss; brk() grows up
          +1 MB gap (CMMC68_MMAP_GAP), then the first mmap
          ...  mmap arena
0x600000  stack reservation (MAXSSIZ = 1 MB), 512 KB initially
          accessible (DFLSSIZ); 64 KB guard below it
0x700000  USRSTACK
```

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

- 128 contexts × 4096 16-bit PTEs, 4 KB pages.
- PTE: `EX(15) | RW(14) | U(13) | M(12) | PPN(11:0)`. M means mapped.
- Rev 1 hardware requires EX on every valid page.
- RW and U are independent, so a supervisor write to a read-only page
  faults.
- Faults arrive as bus errors.
- Control register 0xFD0001 (write-only): bit 7 = enable, bits 0-6 =
  context. Writing it also banks the 8 KB PTE window at 0xFD2000 to that
  context.

The pmap (`cmmc68/pmap.c`, helpers in `cmmc68/ctx_subr.s`) uses the
contexts directly, with no software page tables:

- **Context 0 is the kernel's.** User pmaps get a context on first
  activation. When all 127 are in use, the least recently used one is
  stolen: its mappings are removed and it reloads by faulting. The
  current context and wired pmaps are never stolen. A context switch is
  a single register write.
- **Kernel PTEs** for the dynamic range are kept in a shadow array and
  broadcast to every live context. A newly allocated context is filled
  from the shadow and has its user half cleared.
- **PV lists** (from a pool) track every managed mapping, for
  page_protect/remove and for reference/modified emulation. REF is set
  on fault/enter. Pages are first mapped read-only and become RW (with
  MOD set) on the first write fault.
- **Other contexts** are reached through `mmu_ctx_*`. Those helpers mask
  to IPL 7, switch to a private stack (the PTE window is banked) and
  restore the context register afterwards.
- `-DCMMC68_PMAP_NCTX=n` limits the number of contexts the pmap uses,
  to exercise stealing.

The pmap was stress-tested in the emulator with 16 and with 128
contexts (`test/pmaptest.c`). The test forks until the process table is
full (97 concurrent children), checked
copy-on-write of .data and bss in every child, and went past the
process limit.

## Boot Sequence

1. **Reset**: the ROM overlay provides the first vectors and turns itself
   off. The monitor at 0xFE0200 enters the MRAM image at +0x200, with the
   MMU off. The `reset` instruction re-enables the overlay, so a kernel
   reboot goes back through the monitor.
2. **Bootloader** (`stand/boot/boot.S`, 4 KB, PIC, never writes to MRAM):
   1. Sets the console to 38400 8N1.
   2. Validates the header magic and the kernel checksum.
   3. Gives a ~1 s prompt: `[i]nitrd [r]ootfs [s]ingle`.
   4. Copies the kernel .data image to SRAM 0x800000.
   5. Writes the static map into all 128 contexts:
      - text: MRAM, RO
      - data/bss: SRAM, RW
      - I/O
      - everything else in the kernel half invalid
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
   1. `pmap_bootstrap2()` loads free SRAM and residual MRAM into UVM.
   2. Autoconfiguration: mainbus probes the PI/T and DUART with
      badaddr and attaches them through `config_search`.
   3. Mounts md0 from the root image's physical address.
   4. Starts `/sbin/init`.
5. **Userland**: `/etc/rc` mounts tmpfs on `/tmp` (1 MB) and `/var`
   (512 KB) because the root is read-only, then init starts getty on the
   console.

The default root and single-user mode come from header flags written by
`mkmram.py`. A key pressed at the prompt overrides them.

## Root File Systems

Both images are big-endian FFS with 4 KB blocks, mounted **read-only**
from MRAM:

- `distrib/cmmc68/initrd/`: a static crunchbin of 22 boot essentials
  (init, sh, getty, login, mount, mount_tmpfs, ls, ...). This is the
  rescue root.
- `distrib/cmmc68/rootfs/`: a static crunchbin of ~70 programs (the
  initrd set plus cp, mv, ps, df, sed, awk, grep, find, diff, vi, less,
  bc, ifconfig, route, ping, netstat, ...). This is the default root.

The userland is entirely static. Both images link their crunchbin
against libhack, which replaces jemalloc (it doesn't work on this
machine) and the large locale and passwd code. There are no shared
libraries. 68010 PIC needs toolchain changes (gcc loads the GOT pointer
with a 16-bit offset, and binutils has no 68000 PLT). Even with those, a
dynamic exec measured about 10 times slower than a static one, because
ld.elf_so spends ~3.4 s of CPU time relocating libc on every exec. A
single crunchbin still shares its text between all processes through
the page cache.

Anything that needs to write goes to tmpfs (`/tmp`, `/var`). A
read-write mount of md0 fails with EROFS.

## Console

DUART channel A at 38400 8N1 (`CMMC68_CONS_BAUD`, ACR 0x00 / CSR 0xCC).
Kernel printf is polled. `/dev/console` (major 0 → duart 14,0),
`/dev/tty00` and `/dev/tty01` are interrupt driven: IRQ 2, vector 0x58,
RX drained in a softint. `consinit` sets up channel A for polled
output before autoconfiguration; `duart_attach` then completes the
tty/interrupt setup in the autoconf softc.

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
  cmmc68/
    locore.s          Reset entry, handoff, vectors, context switch, copyin/out
    pmap.c            Context-based pmap (see above)
    ctx_subr.s        Cross-context PTE access helpers
    machdep.c         cpu_startup, consinit, cpu_reboot (via monitor), root setup
    trap.c            Trap/bus-error dispatch, syscalls
    intr.c            Vectored interrupt dispatch
    duart.c           MC68681: console + tty driver
    pit.c             MC68230 PI/T: 100 Hz clock
    clock.c           Clock glue
    mainbus.c         Probes PI/T and DUART, attaches via config_search
    mutex_stubs.s     Spin mutex fast paths (uniprocessor, no DIAGNOSTIC)
  conf/
    CMMC68            Kernel config
    kern.ldscript     Kernel link (text at 0xC00000, data page aligned,
                      .eh_frame discarded)
  stand/
    boot/boot.S       MRAM bootloader (cpp'd, includes cmmc68_mem.h)
    mkmram.py         MRAM image builder
distrib/cmmc68/initrd/, distrib/cmmc68/rootfs/
    Makefile, list, etc.rc, gettytab, master.passwd, ...
etc/etc.cmmc68/ttys   Console getty (std.38400)
```

## Out-of-Tree Modifications

These shared NetBSD sources have cmmc68-specific changes:

| File | Change |
|------|--------|
| `sys/uvm/uvm_km.c` | Disables the vmem qcache for arenas < 2 MB and uses a 4-page quantum cache for arenas < 64 MB, preventing 64 KB pool allocations that exhaust small KVA |
| `sys/uvm/uvm_bio.c` | pmap_kremove in ubc_init for stale PTE cleanup |
| `sys/dev/md.c`, `md.h` | `MEMORY_DISK_RDONLY`: opening a fixed image for writing, or writing to it, fails with EROFS. `MEMORY_DISK_PHYS`: the fixed image address is physical and reads go through the MD hook `md_phys_read()` |
| `sys/conf/files` | `MEMORY_DISK_RDONLY`, `MEMORY_DISK_PHYS` added to opt_md.h |
| `sys/arch/m68k/include/mutex.h`, `m68k/lock_stubs.s` | 68010 adaptive mutex_enter/exit stubs: no casl, so the owner word is updated with interrupts masked (uniprocessor only); spin mutexes branch to mutex_spin_enter/exit |
| `common/lib/libc/arch/m68k/gen/muldi3.S`, `sys/lib/libkern/arch/m68k/Makefile.inc` | 68010 version of __muldi3 (muluw-based; skips zero high words) used in libkern for m68000 instead of the generic C one |
| `sys/crypto/{aes,blake2,chacha}/...` | NO_CRYPTO_SELFTEST guard |
| `bin/sh/Makefile` | SH_FULL guard around SMALLPROG (libedit in ramdisk sh) |
| `share/mk/bsd.sys.mk` | m68000: `-fno-asynchronous-unwind-tables` (no unwind tables in C code) |
| `lib/libc/Makefile` | `MKLIBCMIN` option for a reduced libc |

## Known Issues

1. The hardware-repo docs (`docs/`, the `cmmc-68` README) still describe
   the old memory map, where the kernel was loaded into RAM at boot.
