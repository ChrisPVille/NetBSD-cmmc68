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

Notes:

- The emulator serves the first 4 KB of the image as the "monitor ROM".
  The bootloader detects that it is running from a copy outside MRAM and
  falls back to image base 0.
- The emulator runs faster than real time unless given `-realtime`.
