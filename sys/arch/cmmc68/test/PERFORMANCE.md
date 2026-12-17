# cmmc68 Performance Suite

A fixed set of measurements, so that changes to the kernel, toolchain or
userland show up as numbers. Every result is in **CPU cycles**: the board
can be clocked at different speeds, and cycles stay comparable across
clock speeds.

## How cycles are measured

The PI/T (MC68230) timer runs from the CPU clock divided by 32. The
kernel assumes 8 MHz (`PIT_CLK_HZ` in `pitreg.h`) and interrupts at `hz`
(50), so it counts one tick per `PIT_CLK_HZ / hz` = 160,000 CPU cycles.
On a board running at a different speed, the kernel's idea of seconds
is wrong, but its tick count is still an exact cycle count. Both halves
of the suite measure in ticks and convert:

- `perftest.c` uses `clock_gettime()`. Its only timecounter is the clock
  interrupt, so elapsed ms × `PIT_CLK_HZ / 1000` is a cycle count.
- `perf.py system` reads `kern.cp_time` before and after each workload.
  One `cp_time` tick is `PIT_CLK_HZ / stathz` cycles.

The resolution is therefore one tick (160,000 cycles). Every micro test
runs for at least 200 ticks, and every system window for at least 500,
so the rounding stays under 0.5%.

All numbers include the clock interrupt's share of the CPU, as a program
experiences it. `clock_tick` reports that share on its own. The
floating-point results (`sf_*`, `lm_*`) are the exception: they are
user-mode CPU work, so the clock share and the loop overhead are taken
out, leaving the cycles of the operation itself.

For its first ~11 s of uptime the kernel runs background work that
takes ~10% of the CPU (`boot_background`). `perftest` measures nothing
before 20 s of uptime. Until then it runs 1 s spin windows, and checks
that the last ones match the steady state. `user_cpu_avail` is measured
over at least 16 s (800 ticks).

In the emulator the CPU timing comes from Musashi's 68010 cycle tables,
with no memory wait states. The micro results are identical from run to
run of the same image. A change to unrelated code can still move
`user_cpu_avail` by ~0.5% and `clock_tick` by ~5%, because the kernel's
periodic work falls differently into the 16 s window. The system results
vary by up to ~1%, because the time spent typing commands on the console
shifts where the ticks fall. Treat a change of more than ~2% (~5% for
`clock_tick`) as real. Real hardware adds wait states, so its numbers
will be higher. Compare real-hardware numbers only with other
real-hardware runs.

## Running

Build the kernel, the roots and the tests as usual (see the top-level
README), then, in `sys/arch/cmmc68/test`:

```sh
# Micro: perftest.c runs as /sbin/init in a tiny root (~10 s of wall time).
# mktest.sh links /sbin/fptest with libm and libgcc from the
# distribution build (obj/destdir.cmmc68; override with DESTDIR).
./mktest.sh perftest.c ../compile/CMMC68 /tmp/perf
./perf.py micro /tmp/perf/cmmc68-mram.bin

# System: boots the real rootfs, logs in as root, times shell workloads
# (~15 s of wall time)
python3 ../stand/mkmram.py --boot ../stand/boot/boot.bin \
    --kernel ../compile/CMMC68/netbsd --kernel-bin ../compile/CMMC68/netbsd.bin \
    --initrd ../../../../distrib/cmmc68/initrd/obj/initrd.fs \
    --rootfs ../../../../distrib/cmmc68/rootfs/obj/rootfs.fs --out /tmp/full
./perf.py system /tmp/full/cmmc68-mram.bin
```

Both commands print markdown table rows that can be pasted below.

## Metrics

**Micro** (`perftest.c`; "op" is one iteration):

| Metric | What one op is |
|---|---|
| `user_cpu_avail` | Share of the CPU a user-mode loop gets (`subq.l`/`bne`, 18 cycles per iteration), measured after the boot background |
| `boot_background` | Cycles the kernel took from user code in the 1 s windows before 20 s of uptime, beyond the steady state |
| `clock_tick` | Cycles each clock interrupt takes from that loop: hardclock, statclock, softclock, scheduler, and any periodic kernel threads |
| `getpid` | Null system call round trip |
| `fork_exit_wait` | fork; the child exits; the parent waits |
| `fork_cow8_exit_wait` | The same, but the child first writes 8 COW pages |
| `fork_exec_exit_wait` | fork; the child execs `perftest` itself (a 6 KB static binary), which exits at once |
| `zfod_fault` | One zero-fill page fault (mmap 64 anonymous pages, touch each, munmap) |
| `pipe_roundtrip` | 1 byte to another process and back through two pipes: two context switches |
| `pread_4k` | `pread()` of the same 4 KB of a file on the md root |
| `sf_dadd`, `sf_dmul`, `sf_ddiv` | One double add, multiply, divide: libgcc soft-float, called by compiled code |
| `sf_fadd`, `sf_fmul`, `sf_fdiv` | The same in single precision |
| `lm_sqrt`, `lm_sin`, `lm_exp`, `lm_log`, `lm_atan` | One libm call, arguments 0.03–100 |

The floating-point tests run in `/sbin/fptest`, which `perftest` forks
and execs last, so that the 190 KB binary does not change the fork and
exec numbers.

**System** (`perf.py system`; an empty window, two `sysctl` execs, is
subtracted from each):

| Metric | Workload |
|---|---|
| `boot_to_shell_busy` | Non-idle cycles from clock start to the first shell command (boot, `rc`, getty, login). The bootloader and the kernel's early setup run before the clock starts and are not counted |
| `exec` | `/bin/echo -n` from the shell: fork and exec of the crunched binary |
| `subshell` | `( : )`: fork of the shell |
| `shloop` | One iteration of `while [ $i -lt 1000 ]; do i=$((i+1)); done` (builtins only, all user mode) |
| `ls` | `ls -l /bin` (70 entries) to `/dev/null` |
| `ps` | `ps ax` to `/dev/null` |
| `catkb` | `cat` of the crunched binary (2.3 MB, on md) to `/dev/null`, per KB |
| `cpkb` | `cp` of the crunched binary into tmpfs, per KB |

## Baseline

2026-12-17. NetBSD-current 11.99.11 (kernel and roots of `cmmc-68` at
`560400b96df6`), GCC 14.4, `CMMC68` kernel config (`HZ=50`, 68010 mutex
stubs and `__muldi3`), cmmc-68 emulator.

| Metric | Cycles | ms at 8 MHz |
|---|---:|---:|
| `user_cpu_avail` | 88.23% | |
| `boot_background` | 8,151,985 | 1,019 |
| `clock_tick` | 18,819 | 2.4 |
| `getpid` | 2,803 | 0.35 |
| `fork_exit_wait` | 604,745 | 76 |
| `fork_cow8_exit_wait` | 1,303,703 | 163 |
| `fork_exec_exit_wait` | 1,219,310 | 152 |
| `zfod_fault` | 71,875 | 9.0 |
| `pipe_roundtrip` | 99,421 | 12.4 |
| `pread_4k` | 85,660 | 10.7 |
| `sf_dadd` | 1,486 | 0.19 |
| `sf_dmul` | 5,621 | 0.70 |
| `sf_ddiv` | 4,539 | 0.57 |
| `sf_fadd` | 1,038 | 0.13 |
| `sf_fmul` | 2,161 | 0.27 |
| `sf_fdiv` | 2,114 | 0.26 |
| `lm_sqrt` | 12,777 | 1.6 |
| `lm_sin` | 94,782 | 11.8 |
| `lm_exp` | 85,645 | 10.7 |
| `lm_log` | 98,764 | 12.3 |
| `lm_atan` | 109,558 | 13.7 |
| `boot_to_shell_busy` | 195,040,000 | 24,380 |
| `exec` | 4,624,000 | 578 |
| `subshell` | 3,992,000 | 499 |
| `shloop` | 212,480 | 27 |
| `ls` | 16,896,000 | 2,112 |
| `ps` | 34,048,000 | 4,256 |
| `catkb` | 36,057 | 4.5 |
| `cpkb` | 26,670 | 3.3 |

## Where the cycles go

These follow from the baseline numbers. They show where improvements
would pay off:

- **The clock tick costs ~19K cycles,** 12% of the CPU at 50 Hz, and
  inflates every other number by that share. That matches the idle
  profile in the README ("Clock and Performance"), so a tick costs
  about the same whether or not a process is running.
- **Background work after boot.** For ~11 s after init starts, kernel
  background work takes ~10% of the CPU, 8.2M cycles in all. What it is
  has not been found yet. Separately, PC samples of early boot, before
  the clock starts (so not counted anywhere here), land mostly in
  `SHA256_Transform`.
- **Page faults cost 70–90K cycles each.** That is `zfod_fault`, and
  (`fork_cow8_exit_wait` − `fork_exit_wait`) / 8 ≈ 87K per COW fault. A
  4 KB copy or clear is a large part of that on a 68010, so fewer faults
  matter more than faster fault handling.
- **Exec of a crunched program costs ~4.6M cycles (0.58 s).** An exec of
  a 6 KB static binary costs only ~615K (`fork_exec_exit_wait` −
  `fork_exit_wait`), and sh starts simple commands with `vfork`, so most
  of `exec` is setting up and faulting in the 2.3 MB crunched binary.
  Fewer pages touched at startup would help most. A real `fork` of the
  shell (`subshell`) costs ~4M too, against ~605K for the 6 KB test
  program, so fork cost grows with the size of the address space.
- **System calls are ~2.8K cycles each,** so loops of small syscalls
  are expensive.
- **copyin/copyout run at ~11.5 cycles per byte.** The shared `copy.s`
  moves one long per `move.l`/`moves.l`/`dbf`, so about 47K of
  `pread_4k`'s 85K is the copy to user space. A `movem.l` copy runs at
  ~4.8 cycles per byte. The MMU lets supervisor accesses reach user
  pages and applies write protection to them, so plain moves would
  still honour copy-on-write. They would need an explicit check that
  the range is below `VM_MAXUSER_ADDRESS`, a port-local fix so that
  faults on user addresses are resolved against the user map (the
  shared `trap()` sends supervisor data faults to `kernel_map`), and a
  way to replace the shared `copy.s`.
- **The shell itself is slow:** one trivial loop iteration costs 212K
  cycles in user mode.
- **Floating point is all software:** a double add costs 1.5K cycles,
  a multiply 5.6K, and libm functions 13–110K.

## Bus, DMA and FPU estimates

Worked out from 68000-family timing at zero wait states, not measured.
They size work that would need hardware that does not exist yet.

**Copies.** A bus cycle is 4 clocks for 2 bytes: 4.0 MB/s at 8 MHz
(MB = 10⁶ bytes). Any memory-to-memory copy needs a read and a write
per word, so at most 2.0 MB/s.

| Copy | Cycles per byte | MB/s at 8 MHz |
|---|---:|---:|
| `move.b (a0)+,(a1)+` + `dbra` | 22 | 0.36 |
| `move.l (a0)+,(a1)+` + `dbra` | 7.5 | 1.07 |
| `move.l` unrolled ×16 | 5.2 | 1.55 |
| `movem.l` with 12 registers | 4.8 | 1.67 |
| copyin/copyout (`move.l` + `moves.l` + `dbf`) | ~11.5 | ~0.70 |
| MC68450, two cycles per word, burst | 4.0 | 2.0 |
| MC68450, cycle steal, word / long operands | ~6–7 / ~5–5.5 | ~1.2 / ~1.5 |
| MC68450, single address (device ↔ memory) | 2.0 | 4.0 |
| `movem.l` store-only fill (zeroing) | ~2.15 | ~3.7 |

The emulator does not model 68010 loop mode, and charges a taken
`dbra` 12 cycles where the datasheet gives 10. The DMAC is on the
physical bus, after the MMU, so it needs physical addresses: array
chaining can walk a list of 4 KB pages for ~3 bus cycles each. Memory
to memory, it is only ~20% faster than `movem.l`, stops the CPU for
the whole burst, and loses to the CPU at zeroing. A burst also delays
every interrupt: the console runs at 38,400 baud, and the DUART holds
~4 characters (~1 ms, ~2 KB of burst), so bursts must stay around 1 KB
or use the DMAC's rate-limited auto-request.

**MC68882 at 16 MHz, memory-mapped.** Assuming one wait state per FPU
access, each FPU instruction costs the 68010:

| FPU instruction | CPU cycles |
|---|---:|
| Register to register (command, response) | ~46 |
| Double operand from memory (command, response, two longs, release) | ~135 |
| Double result out (command, polls, two longs read) | ~110–130 |

An add takes the FPU ~28 CPU cycles, a multiply ~38, a divide ~54,
`fsin` ~200 and `fetox` ~250 (68882 figures, still to be checked), so
simple operations are bound by this protocol, not by the FPU. A library
that replaces libgcc's soft-float routines and libm's entry points,
keeping the soft-float ABI, would cost per call:

| Operation | Soft-float (measured) | Direct-issue library (estimate) |
|---|---:|---:|
| Double add / multiply / divide | 1,486 / 5,621 / 4,539 | ~500 / ~520 / ~550 |
| Single add / multiply / divide | 1,038 / 2,161 / 2,114 | ~420 |
| `sqrt` | 12,777 | ~450 |
| `sin` / `exp` / `log` / `atan` | 94,782 / 85,645 / 98,764 / 109,558 | ~600–750 |

Each call loads its operands into the FPU and reads the result back,
because the soft-float ABI passes values in integer registers and on
the stack. Routines that do more per call (a dot product, a polynomial)
keep values in FPU registers within the call, at ~135 cycles per
memory operand. Trapping F-line instructions instead costs ~300–450
cycles per FPU instruction with a lean assembly handler, or ~4K
through `trap()`, and needs a hard-float userland build.

## Planned work

Decided, not yet done. Add a History row when each lands.

**copyin/copyout with `movem.l`.** Expected: ~11.5 → ~4.8 cycles per
byte, so `pread_4k` ~85.7K → ~58K cycles, with similar gains for pipe,
`read`/`write` and exec argument copies. Plan:

- Port-local `copyin`/`copyout` (and `kcopy`-style variants as
  needed) that use plain `movem.l`, relying on the MMU letting
  supervisor accesses reach user pages and enforcing write protection
  for them (check COW on hardware).
- An explicit range check: the whole buffer must lie below
  `VM_MAXUSER_ADDRESS`, failing with EFAULT, since the MMU no longer
  rejects kernel addresses passed in from user space.
- In `buserr10`, rewrite the function code in the frame `trap()` sees
  to user data when the fault address is a user address and
  `pcb_onfault` is set, so faults resolve against the user map (the
  shared `trap()` sends supervisor data faults to `kernel_map`). This
  follows the existing DF rewrite.
- A small guard in the shared `sys/arch/m68k/m68k/copy.s` so the port
  can supply its own routines. This is the only shared change.
- DMA is not worth it here: user buffers would need wiring and
  physical addresses.

**MC68882 library: direct issue, self-contained calls.** Waiting on the
FPU card design. Plan:

- Replace libgcc's soft-float routines and libm's entry points with
  routines that drive the memory-mapped 68882 directly, keeping the
  soft-float ABI and an unpatched GCC. Estimates are in the table
  above.
- Each call is self-contained: write the abort bit on entry (~17
  cycles, also covers a signal handler interrupting a routine), load
  operands, compute, read the result back. No FPU state is kept
  between calls and the kernel never saves or restores FPU registers.
- Each routine is a restartable atomic sequence (`rasctl`), so a
  context switch mid-routine restarts it from the top. Cost: ~1K
  cycles per switch into an FPU-using process for the RAS lookup
  (~30 sequences). Response checking alone is not enough: another
  process can change `fp0` mid-routine and every response still looks
  normal.
- Kernel side: only a way to map the FPU's register page into user
  space (a small device `mmap` or a fixed VA, port-local).
- Hardware requirement: the 68882's user-accessible registers (the CIRs)
  must decode into a 4 KB physical page of their own, page-aligned,
  with nothing else in it. The MMU maps and protects whole 4 KB pages,
  so any other device or register sharing that page would be exposed
  to every process that uses the FPU.
- Rejected for now: lazy FPU ownership (map the page only into the
  owner, switch state on fault, ~2K cycles per owner change). Under
  the soft-float ABI it buys only persistent FPCR/FPSR and a one-entry
  result cache, ~5–10%. DMA to the FPU does not pay either: per-call
  data is 4–16 bytes and a full register save is break-even with the
  CPU.
- Check on hardware: that an abort on an idle 68882 is harmless, and
  the instruction timings above.
- Later, if needed: multi-operation helpers (dot product, polynomial),
  ~316 cycles per dot-product element against ~7,100 in soft-float.

## History

Add a row whenever a change is meant to affect performance, or when a
regression is found. Use the numbers from `perf.py`.

| Date | Commit | Change | clock_tick | getpid | fork_exit_wait | zfod_fault | exec | boot_to_shell_busy |
|---|---|---|---:|---:|---:|---:|---:|---:|
| 2026-12-16 | `dc8b46e995b3` | Baseline (move to 11.99.11, GCC 14) | 33,239\* | 2,816 | 614,736 | 71,785 | 4,632,000 | 195,200,000 |
| 2026-12-17 | `560400b96df6` | Suite only: measure after the boot background; soft-float and libm tests | 18,819 | 2,803 | 604,745 | 71,875 | 4,624,000 | 195,040,000 |

\* Measured while the boot background was still running, so it
counted that work as clock cost. Not comparable with later rows.
