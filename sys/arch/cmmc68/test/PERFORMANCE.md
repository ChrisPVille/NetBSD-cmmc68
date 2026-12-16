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
experiences it. `clock_tick` reports that share on its own.

In the emulator the CPU timing comes from Musashi's 68010 cycle tables,
with no memory wait states. The micro results are identical from run to
run. The system results vary by up to ~1%, because the time spent typing
commands on the console shifts where the ticks fall. Treat a change of
more than ~2% as real. Real hardware adds wait states, so its numbers
will be higher. Compare real-hardware numbers only with other
real-hardware runs.

## Running

Build the kernel, the roots and the tests as usual (see the top-level
README), then, in `sys/arch/cmmc68/test`:

```sh
# Micro: perftest.c runs as /sbin/init in a tiny root (~5 s of wall time)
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
| `user_cpu_avail` | Share of the CPU a user-mode loop gets (`subq.l`/`bne`, 18 cycles per iteration) |
| `clock_tick` | Cycles each clock interrupt takes from that loop: hardclock, statclock, softclock, scheduler |
| `getpid` | Null system call round trip |
| `fork_exit_wait` | fork; the child exits; the parent waits |
| `fork_cow8_exit_wait` | The same, but the child first writes 8 COW pages |
| `fork_exec_exit_wait` | fork; the child execs a 5 KB static binary that exits at once |
| `zfod_fault` | One zero-fill page fault (mmap 64 anonymous pages, touch each, munmap) |
| `pipe_roundtrip` | 1 byte to another process and back through two pipes: two context switches |
| `pread_4k` | `pread()` of the same 4 KB of a file on the md root |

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

2026-12-16. NetBSD-current 11.99.11 (`cmmc-68` at `dc8b46e995b3`),
GCC 14.4, `CMMC68` kernel config (`HZ=50`, 68010 mutex stubs and
`__muldi3`), cmmc-68 emulator.

| Metric | Cycles | ms at 8 MHz |
|---|---:|---:|
| `user_cpu_avail` | 79.22% | |
| `clock_tick` | 33,239 | 4.2 |
| `getpid` | 2,816 | 0.35 |
| `fork_exit_wait` | 614,736 | 77 |
| `fork_cow8_exit_wait` | 1,303,703 | 163 |
| `fork_exec_exit_wait` | 1,285,714 | 161 |
| `zfod_fault` | 71,785 | 9.0 |
| `pipe_roundtrip` | 100,298 | 12.5 |
| `pread_4k` | 85,283 | 10.7 |
| `boot_to_shell_busy` | 195,200,000 | 24,400 |
| `exec` | 4,632,000 | 579 |
| `subshell` | 3,968,000 | 496 |
| `shloop` | 212,800 | 27 |
| `ls` | 16,864,000 | 2,108 |
| `ps` | 33,888,000 | 4,236 |
| `catkb` | 36,057 | 4.5 |
| `cpkb` | 26,635 | 3.3 |

## Where the cycles go

These follow from the baseline numbers. They show where improvements
would pay off:

- **The clock tick is the largest fixed cost.** Each tick takes ~33K
  cycles while a process runs, which is 21% of the CPU at 50 Hz and
  inflates every other number by the same share. With the shell idle,
  the earlier profiler measured about half that (README, "Clock and
  Performance"), so roughly half the per-tick cost appears only when a
  user process is running (statclock accounting, scheduler, AST and
  preemption).
- **Page faults cost 70–90K cycles each.** That is `zfod_fault`, and
  (`fork_cow8_exit_wait` − `fork_exit_wait`) / 8 ≈ 86K per COW fault. A
  4 KB copy or clear is a large part of that on a 68010, so fewer faults
  matter more than faster fault handling.
- **Exec of a crunched program costs ~4.6M cycles (0.58 s).** An exec of
  a 5 KB static binary costs only ~670K (`fork_exec_exit_wait` −
  `fork_exit_wait`), and sh starts simple commands with `vfork`, so most
  of `exec` is setting up and faulting in the 2.3 MB crunched binary.
  Fewer pages touched at startup would help most. A real `fork` of the
  shell (`subshell`) costs ~4M too, against ~615K for the 5 KB test
  program, so fork cost grows with the size of the address space.
- **System calls are ~2.8K cycles each,** so loops of small syscalls
  are expensive. `pread_4k` adds ~82K for a 4 KB copy through a UBC
  window. Each mapping of a kernel window is written into every live
  MMU context.
- **The shell itself is slow:** one trivial loop iteration costs 213K
  cycles in user mode.

## History

Add a row whenever a change is meant to affect performance, or when a
regression is found. Use the numbers from `perf.py`.

| Date | Commit | Change | clock_tick | getpid | fork_exit_wait | zfod_fault | exec | boot_to_shell_busy |
|---|---|---|---:|---:|---:|---:|---:|---:|
| 2026-12-16 | `dc8b46e995b3` | Baseline (move to 11.99.11, GCC 14) | 33,239 | 2,816 | 614,736 | 71,785 | 4,632,000 | 195,200,000 |
