# cmmc68 kernel test harness

These are freestanding tests that run as `/sbin/init`, plus a script that
drives the emulator. They test the kernel without depending on libc or
the userland ABI. Every test reports its result through its exit code,
which shows up in the kernel's `panic: init died (signal 0, exit N)`.

| File | Purpose |
|------|---------|
| `emu_run.py` | Boots an image in `sim -boot -pty`, prints console output from channel A, and can send scripted input |
| `mktest.sh` | Compiles a test into a 512 KB FFS root and wraps it in an MRAM image. For `perftest.c` it also builds `/sbin/fptest`, linked with libm and libgcc from the distribution build, and `/sbin/fptest882`, linked with libfp882 (`../fp882`, built with GNU make) ahead of them. A test that includes `fp882.h` is linked with libfp882 and its self-test |
| `pmaptest.c` | fork/COW/context-steal stress test. Exit N < 200 = pass, where N = children forked in round 1 (it should stop at NPROC - 3) |
| `memtest.c` | Out-of-memory test: a child maps anonymous memory until the kernel kills it, three times. Exit 103 = pass |
| `kmemtest.c` | `/dev/mem` and `/dev/kmem` access checks: the kernel image and RAM can be read, kernel text cannot be written, and device space, the monitor ROM and unmapped addresses are refused. `mktest.sh` passes it the address of a kernel `.data` word. Exit 77 = pass |
| `nxtest.c` | No-execute test: children call a two-byte function placed in `.data`, on the stack and in mmap'd memory with and without `PROT_EXEC`, including permission added and removed with `mprotect`. Exit 66 = pass. Needs the rev 2 MMU: with `CMMC68_MMU_REV1` defined everything is executable and it exits 1 |
| `tctest.c` | PI/T timecounter test: the monotonic clock read 20,000 times across several hundred ticks never steps back, moves in steps far shorter than a tick, and times a loop of known length correctly. Exit 55 = pass |
| `perftest.c` | Kernel microbenchmarks in CPU cycles (boot background, clock tick, syscall, fork, exec, faults, pipes, reads), then soft-float and libm costs from `/sbin/fptest` and the same operations on the MC68882 from `/sbin/fptest882`. Exit 99 = finished. See `PERFORMANCE.md` |
| `fputest.c` | MC68882 test: libfp882's self-test, then per-LWP FPU state in the kernel (two processes alternating, a change of owner in the middle of an instruction, signal handlers, fork, exec, threads) and the cost of a change of owner. Exit 88 = pass; exit 89 = no FPU card (a child's first access ended in SIGBUS) |
| `perf.py` | Performance suite driver: `perf.py micro` runs perftest, `perf.py system` times shell workloads on the rootfs |
| `PERFORMANCE.md` | How the suite measures cycles, the baseline, and the history of results |
| `multiuser.py` | Multi-user load test on the full root image: logs in on both DUART channels and loads the machine until it reaches a limit (users running loops and pipelines, sleeping processes, memory), recording free kernel VA, free RAM and response time at each step, and checks that both logins answer afterwards. See "Load test" below |
| `contest.c` | Console tty write and read. Exit = the first character typed |
| `spec` | mtree spec for the test root (`/dev/console`, `/dev/mem`, `/dev/kmem`, `/sbin/init`, optional `/sbin/fptest` and `/sbin/fptest882`) |

Example:

```sh
./mktest.sh pmaptest.c /path/to/compile/CMMC68 /tmp/pt
./emu_run.py /tmp/pt/cmmc68-mram.bin 200 'init died=>'
./mktest.sh memtest.c /path/to/compile/CMMC68 /tmp/mt
./emu_run.py /tmp/mt/cmmc68-mram.bin 200 'init died=>'
./mktest.sh contest.c /path/to/compile/CMMC68 /tmp/ct
./emu_run.py /tmp/ct/cmmc68-mram.bin 60 'type: =>Z\r'
./mktest.sh tctest.c /path/to/compile/CMMC68 /tmp/tc
./emu_run.py /tmp/tc/cmmc68-mram.bin 120 'init died=>'
./mktest.sh fputest.c /path/to/compile/CMMC68 /tmp/ft
EXIT_ON='init died' ./emu_run.py /tmp/ft/cmmc68-mram.bin 200
```

`emu_run.py image seconds ['regex=>reply' ...]`. Environment variables:

- `SIM`: emulator binary (default `~/git/cmmc-68/emu/cmmc-68/build/sim`)
- `EMULOG`: the `-log` categories (default `serial`; `mmu` is far too
  slow to use)
- `DUMP_AT=s` and `DUMP_EVERY=s`: send SIGUSR2 to dump the CPU state.
  Use these for crude PC profiling with `GREP='PPC:'` and addr2line on
  `netbsd.gdb`.
- `EXIT_ON=regex`: stop as soon as the console output matches
- `FULLLOG=1`: keep all emulator log output
- `GREP=regex`: keep only the emulator log lines that match

Useful kernel build knobs for testing (pass them via `DEBUG=` to make):

- `-DCMMC68_PMAP_NCTX=16`: the pmap uses only 16 contexts, which forces
  stealing.
- `options NPROC=n` in the config.

## Load test

```sh
./multiuser.py /path/to/obj/image/cmmc68-mram.bin
```

`multiuser.py` needs the full root image, not a test root. It logs in as
root on the console and on `ttyd1` and runs three phases, each to a
limit:

- **users**: one more "user" per step, alternating between the logins.
  A user is a shell CPU loop, a loop of a four-stage pipeline and a
  shell holding 128 KB.
- **processes**: sleeping processes until fork fails.
- **memory**: shells that each build and hold 128 KB, until the kernel
  kills one or one cannot be started.

Every step prints the free kernel VA (`sysctl machdep`), free RAM, the
process count, and the time `ls -l /bin` plus `ps ax` take on the
second login, in seconds of the machine's clock. After each phase the
load is stopped and both logins must answer; that is the pass
criterion. When the kernel kills a login shell for lack of memory, the
test logs in again and counts it.

The emulator has 3 MB more RAM than the standard machine, so the test
first pins 3 MB in a tmpfs (`BALLAST_KB`). The whole run takes about six
minutes. Results with the 4 MB kernel VA and `NPROC=40` (2026-12-21):

| | Result |
|---|---|
| Idle, two logins | 692 KB kernel_map and 1140 KB kmem free; probe 6 s |
| users | 3 users (22 processes): 524 KB and 712 KB free, probe 106 s. With 4 the process table is full and commands fail with EAGAIN. Probe time grows by about 30-45 s per user, each of which keeps the CPU busy |
| processes | fork fails at 34 sleeping processes (41 in all). RAM is nearly gone by then: 24 KB free at 32, and the kernel killed one `ps` for lack of memory. Kernel VA: 436 KB and 616 KB free |
| memory | the kernel killed a shell ("out of swap") with 30 holders; two login shells were among the casualties over the run and getty brought the logins back |
| After each phase | both logins answer; free RAM returns to about 1.3 MB of the 1.6 MB at the start (the rest is page cache) |

So with the standard 4.5 MB of RAM, memory and the process table run
out at about the same point, and kernel VA never falls below 420 KB.
Running out of memory ends in the kernel killing processes, which can
include a login shell; it did not hang or panic.

Notes:

- The emulator serves the first 4 KB of the image as the "monitor ROM".
  The bootloader detects that it is running from a copy outside MRAM and
  falls back to image base 0.
- The emulator runs faster than real time unless given `-realtime`.
