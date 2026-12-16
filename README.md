# NetBSD/cmmc68 Source Tree

NetBSD source tree with the cmmc68 port: a custom MC68010 board with a
24-bit address bus, 8 MB of non-volatile MRAM, 4 MB of SRAM and a custom
page-table MMU with 128 hardware contexts.

Based on NetBSD 11.99.5 (current as of early 2026).

The machine is designed to be freestanding. The kernel, its root file
systems and the bootloader are written to MRAM once and run in place
from there. Nothing is downloaded at boot.

## Status

Everything below has been checked in the emulator.

**Works**
- Boot from MRAM: the bootloader checks the kernel checksum and offers
  a root choice (initrd/rootfs/single). The kernel runs in place, with
  text read-only in MRAM.
- Reboot through the monitor, including after a panic.
- Autoconfiguration: mainbus, the PI/T clock (50 Hz), the DUART
  console/tty, and mem.
- A context-based pmap using all 128 MMU contexts, with fork and
  copy-on-write. Up to 100 processes (`NPROC`); after that, fork fails
  with EAGAIN.
- Multi-user boot to a login on the DUART console at 38400 baud.
- Static crunched roots: the initrd (22 programs) and the rootfs (~70).
  Both are read-only, with tmpfs on `/tmp` and `/var`.

**Not yet**
- No storage or network hardware: the only disk is the read-only md
  root, and there is no swap and no persistent writable file system.
- Exec is slow: each command takes about 1-2 s to start.
- The 512 KB of spare MRAM is simply given to UVM as ordinary pages.
- The hardware-repo docs (`docs/`, the `cmmc-68` README) still describe
  the old memory map, where the kernel was loaded into RAM at boot.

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

## Clock and Performance

The PI/T interrupts at `hz`, 50 by default (`options HZ` in the
config; `PIT_PRELOAD(hz)` in `pitreg.h`). There is no hardware
timecounter: NetBSD's clockinterrupt timecounter counts ticks, so time
resolution is one tick (20 ms).

At 8 MHz the clock tick is the main fixed cost. The MI timecounter,
callout and scheduler code takes ~16K cycles (2 ms) per tick. The
measurements below come from the emulator's cycle profiler: idle is
`sleep 10` at the shell, and "work" is the CPU time of a fixed command
mix with the idle overhead subtracted.

| Kernel | Idle CPU | Work |
|--------|----------|------|
| 100 Hz, generic C paths (before) | 28.9% | 15.7 s |
| 100 Hz, 68010 `__muldi3` only | 22.6% | 15.8 s |
| 100 Hz, + mutex stubs | 19.8% | 14.3 s |
| 50 Hz, + mutex stubs (current) | 12.6% | 14.2 s |

Two port files provide the fast paths. Neither changes shared code:
- `cmmc68/mutex_stubs.s`: mutex fast paths. The shared m68k stubs need
  `casl`, which the 68010 lacks, so the port masks interrupts instead
  (it is uniprocessor).
- `cmmc68/muldi3_68010.s`: a 68010 `__muldi3`, linked ahead of libkern's
  generic C version.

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
    pit.c             MC68230 PI/T: system clock at hz
    clock.c           Clock glue
    mainbus.c         Probes PI/T and DUART, attaches via config_search
    mutex_stubs.s     68010 mutex fast paths (adaptive and spin)
    muldi3_68010.s    68010 __muldi3 for the kernel (timecounter math)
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

## Changes to Shared NetBSD Code

The port should live in `sys/arch/cmmc68`, `distrib/cmmc68` and
`etc/etc.cmmc68`. Every change outside those directories has to be
carried forward on each merge from upstream. This section lists all of
them, relative to the upstream base (the parent of `ceac0e060035`):

```
git diff ceac0e060035^ HEAD -- . ':!sys/arch/cmmc68' ':!distrib/cmmc68' ':!etc/etc.cmmc68'
```

Each change is listed with what it does and whether it can go away.

### Needed to add a port

These are the same kind of change any new NetBSD port makes. They are
small and unlikely to conflict.

| File | Change |
|------|--------|
| `build.sh` | `MACHINE=cmmc68 MACHINE_ARCH=m68000` |
| `share/mk/bsd.own.mk` | Adds cmmc68 to `MACHINES.m68000`. Turns off `MKPIE` for m68000, which affects sun2 too (the userland is static, and 68010 PIC doesn't work without toolchain changes) |
| `tools/headerlist` | cmmc68 `disklabel.h`, `elf_machdep.h` |
| `sys/arch/m68k/include/Makefile` | Installs `m68k/fcode.h`, which cmmc68's `<machine/fcode.h>` includes |
| `sys/arch/m68k/include/fcode.h` | `!__ASSEMBLER__` guard around the inline functions, because cmmc68's `asm.h` includes it. **Could be port-local:** `asm.h` could define the few `FC_*` constants itself |

### Kernel: functional changes

| File | Change | Needed? |
|------|--------|---------|
| `sys/dev/md.c`, `sys/dev/md.h`, `sys/conf/files` | Two new md options, off by default. `MEMORY_DISK_RDONLY`: a fixed image refuses writes with EROFS. `MEMORY_DISK_PHYS`: the fixed image address is physical, and reads go through the MD hook `md_phys_read()`. | **Yes**, by design: the root is read-only in MRAM and costs no KVA. |
| `sys/uvm/uvm_km.c` | No vmem quantum cache on `kmem_va_arena` when kmem is under 2 MB. Otherwise the qcache imports 64 KB spans, which fragments a small KVA. Also adds an unused `error` variable and a blank line (noise). | **Yes** for now. It changes behavior only for kernels with less than 2 MB of kmem, which this port is. |
| `sys/crypto/aes/aes_ccm.c`, `aes/aes_impl.c`, `blake2/blake2s.c`, `chacha/chacha_impl.c` | A `NO_CRYPTO_SELFTEST` guard skips the boot-time known-answer tests, which are slow on a 68010. The config sets it in `CPPFLAGS`. | Optional; it saves boot time. Off by default. |
| `sys/uvm/uvm_physseg.c` | `uvm_physseg_plug()` adds the pages to `physmem`. Every port that sets `physmem` itself would double count. | **No, should move:** set `physmem` in `pmap_bootstrap2()`, as other ports do, then revert. |
| `sys/uvm/uvm_bio.c` | `pmap_kremove()` of the UBC window in `ubc_init()`. Written for when the bootloader pre-mapped all kernel VA. | **Probably not any more.** The bootloader now leaves dynamic kernel VA invalid. Revert and retest. |
| `sys/uvm/uvm_pdaemon.c` | The pagedaemon sleeps one second (`kpause`) when it has nothing to do instead of looping. A workaround for busy looping when KVA ran out. Changes pagedaemon behavior on every port. | **Probably not.** KVA is no longer the limit (8 MB, RAM runs out first). Revert and retest with the fork-until-out-of-memory test. |
| `sys/kern/subr_autoconf.c` | `mountroot_config_threads` 2 → 0: skips two mountroot config kthreads (saves ~16 KB of u-areas). | Optional. Small saving; affects every port. |
| `sys/kern/init_main.c` | Always prints "init: trying"; hides ENOENT exec errors; drops "init: not found"; removes comments. | **No:** cosmetic. Revert. |
| `sys/kern/kern_synch.c` | `#include <m68k/pcb.h>` in an MI file (breaks non-m68k kernels), plus braces and marker comments. | **No:** debugging leftovers. Revert. |

### Kernel: no functional effect

These differ from upstream only by whitespace, blank lines, comments,
an equivalent rewrite, or the removal of `DEBUG`-only printfs. They can
all be reverted with no effect on the port, and doing so removes most of
the merge-conflict surface:

`sys/arch/m68k/m68k/m68k_syscall.c`, `sys/arch/m68k/m68k/switch_subr.s`,
`sys/dev/md_root.c`, `sys/kern/exec_elf.c`, `sys/kern/kern_exec.c`,
`sys/kern/kern_fork.c`, `sys/kern/kern_lwp.c`, `sys/kern/kern_rwlock.c`,
`sys/kern/kern_softint.c`, `sys/kern/kern_timeout.c`,
`sys/kern/subr_vmem.c`, `sys/kern/vfs_lookup.c`, `sys/kern/vfs_mount.c`,
`sys/kern/vfs_syscalls.c`, `sys/ufs/ufs/ufs_lookup.c`,
`sys/uvm/uvm_fault.c`.

### Userland and build

| File | Change | Needed? |
|------|--------|---------|
| `share/mk/bsd.sys.mk` | m68000: `-fno-asynchronous-unwind-tables -fno-unwind-tables`. Unwind tables add ~15% to every binary, and nothing on the port uses them. Affects sun2 too. | Optional (size). |
| `lib/libc/Makefile` | `MKLIBCMIN` option for a reduced libc | For the crunched roots |
| `usr.bin/login/Makefile` | No `LOGIN_CAP` in crunched builds | For the crunched roots |
| `usr.bin/login/common.c` | `rootterm()` allows root on a tty that `getttynam()` can't find. **This weakens login security.** The reason isn't recorded; `/dev/console` is listed as secure in `etc/etc.cmmc68/ttys`. | Find out why, then revert. |
| `etc/MAKEDEV` | Generated file, committed; deleted in the working tree | Repo housekeeping |
| `.gitignore`, `README.md` | Repo only | n/a |

### Not changed

The toolchain (gcc, binutils) is stock. The 68010 code generation
problems were avoided rather than patched: the userland is static
instead of PIC, and the kernel fast paths that the shared m68k code
builds on `casl` are written in port files. `sys/uvm/uvm_page.c` was
changed at one point and has been restored to upstream.
