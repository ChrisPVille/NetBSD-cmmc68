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
is wrong, but its count is still an exact cycle count. Both halves of
the suite convert from it:

- `perftest.c` uses `clock_gettime()`. The timecounter is the PI/T
  counter itself, so elapsed ms × `PIT_CLK_HZ / 1000` is a cycle count.
- `perf.py system` reads `kern.cp_time` before and after each workload.
  One `cp_time` tick is `PIT_CLK_HZ / stathz` cycles.

`perftest.c` rounds to 1 ms (8,000 cycles) and `cp_time` to one tick
(160,000 cycles). Every micro test runs for at least 200 ticks, and
every system window for at least 500, so the rounding stays under 0.5%.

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
| `sf_dot16` | Dot product of two 16-element double arrays, compiled C, soft-float |
| `fp_dadd` … `fp_fdiv`, `fm_sqrt` … `fm_atan`, `fp_dot16` | The same operations and the same source, linked with libfp882: each call runs on the MC68881/MC68882 |
| `fp_dot16_lib` | The same dot product in one call of libfp882's `fp882_dot()`, which keeps the sum in the FPU |

The floating-point tests run in `/sbin/fptest`, which `perftest` forks
and execs last, so that the 190 KB binary does not change the fork and
exec numbers. `/sbin/fptest882` is the same source linked with
libfp882 (`../fp882`) ahead of libm and libgcc; `perftest` runs it
after `fptest`. Without the FPU card it dies on its first FPU access
and `perftest` reports the `fp_*` and `fm_*` tests as skipped.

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

- **The clock tick cost ~19K cycles,** 12% of the CPU at 50 Hz, and
  inflated every other number by that share. It is ~12K since the
  "Tick cost" row of the history: the timecounter update runs every
  fifth tick, and the atomic operations and the 64-bit divide have
  68010 versions. The protocol timers are the largest part left (~3K).
- **Background work after boot.** For ~11 s after init starts, kernel
  background work takes ~10% of the CPU, 8.2M cycles in all. What it is
  has not been found yet. Separately, PC samples of early boot, before
  the clock starts (so not counted anywhere here), land mostly in
  `SHA256_Transform`.
- **Page faults cost 70–90K cycles each.** That is `zfod_fault`, and
  (`fork_cow8_exit_wait` − `fork_exit_wait`) / 8 ≈ 87K per COW fault. A
  4 KB copy or clear is a large part of that on a 68010, so fewer faults
  matter more than faster fault handling.
  (2026-12-29: a zero-fill fault is 48,600 since the clear went from
  22,500 cycles to about 10,000 and the code around it was built for
  speed; see the history. A copy cannot gain as much: two reads and two
  writes of the bus are 16 of its 19 cycles a long word. What is left
  of a fault is some 3,000 instructions of UVM, and the next step is
  fewer faults: several pages a fault, or memory made resident in one
  call.)
- **Exec of a crunched program costs ~4.6M cycles (0.58 s).** An exec of
  a 6 KB static binary costs only ~615K (`fork_exec_exit_wait` −
  `fork_exit_wait`), and sh starts simple commands with `vfork`, so most
  of `exec` is setting up and faulting in the 2.3 MB crunched binary.
  Fewer pages touched at startup would help most. A real `fork` of the
  shell (`subshell`) costs ~4M too, against ~605K for the 6 KB test
  program, so fork cost grows with the size of the address space.
- **System calls are ~2.8K cycles each,** so loops of small syscalls
  are expensive.
- **copyin/copyout ran at ~11.5 cycles per byte** with the shared
  `copy.s`, which moves one long per `move.l`/`moves.l`/`dbf`: about
  47K of `pread_4k`'s 85K was the copy to user space. Since 2026-12-22
  the port has its own, at 7.5 cycles per byte in the emulator; see
  "copyin/copyout" below.
- **The shell itself is slow:** one trivial loop iteration costs 212K
  cycles in user mode.
- **Floating point is software unless a program links libfp882:** a
  double add costs 1.5K cycles, a multiply 5.6K, and libm functions
  13–110K. On the FPU card the same calls cost 270–500 cycles (see
  "MC68881/MC68882 library" below). The userland in the roots is not
  linked with libfp882.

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

**MC68881/MC68882, memory-mapped.** The estimates that were here are
replaced by the measurements under "MC68881/MC68882 library" below.
Two alternatives were estimated and not built: trapping F-line
instructions costs ~300–450 cycles per FPU instruction with a lean
assembly handler, or ~4K through `trap()`, and needs a hard-float
userland build.

## Device data with and without the DMA card (2027-01-01)

The DMA card is optional. Every driver that uses it works without it:
the floppy and SCSI cards move their data by the CPU (programmed
I/O), the Ethernet cards copy their frames by the CPU. Checked in the
emulator with `-dmac none`: `scsitest.py` (every step, with
`SIMARGS="-dmac none"`), `ethtest.py` (the same way; its `dma` step
then has nothing to check) and `fdtest.py`, whose `pio:` steps are
that machine. The same tests pass with the card. A DMA card that is
there with a device card's link (J10) not cabled to it is covered
too: the floppy and the SCSI driver each notice at the first transfer
that the channel does not answer, say so and go on by the CPU (the
`nocable` step of `fdtest.py` and of `scsitest.py`).

**These figures are estimates.** No card of the four exists yet. They
come from the emulator, whose devices answer at once: a disk has no
seek and no rotation there, a tape no tape, and only the floppy drive
keeps real time. So for SCSI they are the machine's side alone, the
most it could do with a device that is never the limit. The emulator
also moves DMA data in no time; the column "on the bus" adds the
MC68450's bus cycles from the data sheets (0.5 us a byte, single
address in both directions, at 8 MHz with no wait states; in burst
mode the CPU stands still that long). Measure on hardware when there
is some, with the tool below, and replace this table.

Measured with `iobench` (below): raw device, 4 MB for the SCSI disk
and CD-ROM, 2 MB for the tape, 0.5 MB for the floppy disk. KB is 1024
bytes. "CPU left" is the idle share of the run. Taken again on
2027-01-01, when data out became single address like data in (the
memory cards drive one byte lane in a byte read now, `hw/TODO.md`
SYS-8, and so do the emulator's); the figures of 2026-12-23, with
data out dual address and a kernel a week older, are in the last
column for the rows that the change is about.

| Transfer | Without the DMA card | CPU left | With it, emulator | With it, on the bus | CPU left | On the bus, 2026-12-23 |
|---|---:|---:|---:|---:|---:|---:|
| SCSI disk, read, 16 KB a command | 68 KB/s | 0% | 307 KB/s | 266 KB/s | 0% | 234 KB/s |
| SCSI disk, write, 16 KB | 60 KB/s | 0% | 240 KB/s | 214 KB/s | 0% | 146 KB/s |
| SCSI disk, read, 512 bytes | 13.6 KB/s | 0% | 15.5 KB/s | 15.4 KB/s | 0% | 12.5 KB/s |
| SCSI disk, write, 512 bytes | 12.9 KB/s | 0% | 15.0 KB/s | 14.9 KB/s | 0% | 11.9 KB/s |
| SCSI CD-ROM, read, 16 KB | 67 KB/s | 0% | 310 KB/s | 268 KB/s | 0% | 234 KB/s |
| SCSI tape, write, 10 KB records | 56 KB/s | 0% | 189 KB/s | 172 KB/s | 0% | 112 KB/s |
| SCSI tape, read, 10 KB records | 63 KB/s | 0% | 232 KB/s | 208 KB/s | 0% | 169 KB/s |
| Floppy disk (8" DSDD, 26 x 256), read, a track a call | 12.9 KB/s | 0% | 19.5 KB/s | 19.5 KB/s | 89% (about 86%) | |
| Floppy disk, write, a track a call | 12.9 KB/s | 0% | 19.6 KB/s | 19.6 KB/s | 89% (about 81%) | |
| Floppy disk, read, one sector a call | 1.4 KB/s | 0% | 1.4 KB/s | 1.4 KB/s | 88% | |
| Ethernet, TCP in (700 KB) | 53 KB/s | | 53 KB/s | 53 KB/s | | |
| Ethernet, TCP out | 50 KB/s | | 50 KB/s | 50 KB/s | | |

What single address did for data out is the write rows against the
read rows: a disk write went from 146 to 214 KB/s on the bus and a
tape write from 112 to 172. The reads, which were single address
before, gained a seventh (234 to 266 KB/s) and the rows without the
card a tenth: that much is not the DMA card's doing but the kernel's,
which is a week newer; which of its changes it was has not been
looked for.

What the table says:

- **SCSI, large transfers: four times the rate.** By the CPU a byte
  costs a loop of about 100 clocks (read STATUS, test, move, count);
  by DMA one bus cycle. What is left with DMA is
  the cost of a command, about 20 ms whatever it moves (five
  interrupts and the SCSI layer), and the 16 KB limit of one command
  (`MAXPHYS`): 16 KB in 53 ms. Writes are still slower than reads
  (68 ms), though no longer by a second bus cycle; where the rest
  goes has not been measured.
- **SCSI, single sectors: no difference worth having.** 512 bytes are
  4 ms by the CPU against 80 ms for the command.
- **SCSI never leaves the CPU idle in the emulator**, with or without
  DMA, because the device is never waited for. With a real disk the
  DMA card's transfers are bursts of 16 KB at most (8 ms) and the time the disk takes is idle
  either way. By the CPU the data phase runs with disk interrupts
  off, 0.2 s for 16 KB.
- **Floppy disk: half as fast again and the CPU back.** The disk
  sets the pace (500 kbit/s, six turns a second, 40 KB/s under the
  head). With DMA a track is one command and one turn, and another
  turn goes on finding the start; by the CPU it is two passes over
  the track, every other sector, three turns. The larger gain is the
  CPU: by the CPU it waits for every byte with interrupts off, so
  nothing else runs and serial input is lost; with DMA the process
  sleeps and nine tenths of the machine are free. (The figures in
  brackets take the MC68450's cycles off: 0.5 us of every 16 us a
  byte for a read and about 1.3 us for a write, whose cycle the card
  holds until the WD2793 has the byte.)
- **Ethernet: none.** TCP at this rate is the protocol code and the
  checksum, not the copy between the card's window and the mbufs:
  a 1500 byte frame is about 1 ms by the CPU and 0.75 ms by the DMA
  card, against 28 ms a frame for everything else. (The peer here is
  a script on the host; "Ethernet test" in `README.md` has what that
  does to the figures.)

### On a real machine: `iobench`

`/usr/bin/iobench` is in the root image (`distrib/cmmc68/common/iobench`,
a shell script around `dd`, `nc` and `sysctl kern.cp_time`). It first
says how the drivers on this machine move their data (what `dmac0`,
`esp0`, `fdc0` and `le0` said when they attached), then gives one
line a measurement: amount, seconds, KB/s, and the CPU's time over the
run as user, system, interrupt and idle shares, less what the
measuring itself costs (starting `dd` is seconds of CPU here; a run
that moves nothing is taken off).

```sh
iobench /dev/rsd0c                  # read 256 KB in 16 KB blocks
iobench -k 4096 /dev/rsd0c          # 4 MB: a run should last 10 s or more
iobench -k 512 -b 512 /dev/rsd0c    # single sectors
iobench -w -k 4096 /dev/rsd0c       # WRITES ZEROS from the start of the disk
iobench -k 4096 /dev/rcd0c          # CD-ROM
iobench -w -k 2000 -b 10k /dev/rst0 # tape, then read it back:
iobench -k 2000 -b 10k /dev/rst0
iobench -k 512 -b 6656 /dev/rfd0a   # floppy disk, a track a call (26 x 256)
iobench -w -k 512 -b 6656 /dev/rfd0a
iobench -k 128 -b 256 /dev/rfd0a    # a sector a call

# Ethernet, against a faster machine at 192.168.1.1:
#   there: nc -l 5001 > /dev/null
iobench -s 192.168.1.1 5001 -k 1024
#   there: dd if=/dev/zero bs=1k count=1024 | nc -N -l 5001
iobench -r 192.168.1.1 5001
```

To fill in the table, run the list twice: as the machine is, and
without the DMA card. Without it means the card out of the backplane,
or for the SCSI and floppy cards alone the DMA link cable (J10) off
(both drivers notice a channel that does not answer and go on by the
CPU), or the kernel configuration flags `esp0 flags 0x01`, `fdc0 flags 0x02`,
`le* flags 0x02`, which need a kernel build. The first lines of the
output say which machine it was. Also worth a run each: a disk that
agrees to synchronous transfers against one that does not (`dmesg`
says `sync` or `async` per device; the emulator shows no difference
because it has no bus), and block sizes between 512 bytes and 16 KB,
to see where the cost of a command stops mattering.

On real hardware the kernel's seconds are seconds only at 8 MHz (see
"How cycles are measured"): at another clock the KB/s figures scale
with it, the CPU shares do not.

In the emulator the same runs are

```sh
sim -pty -scsi0 disk.img -scsi3 cd.img,cdrom -scsi4 tape.tap,tape \
    -fd0 floppy.img [-dmac none] cmmc68-mram.bin
```

with a 20 MB disk image, any file of 4 MB or more as the CD-ROM, an
empty file as the tape and a file of 1,025,024 zero bytes as the
floppy disk; the Ethernet figures are `ethtest.py` with
`STEPS=tcp-in,tcp-out TCP_KB=700`, with and without
`SIMARGS="-dmac none"`.

## MC68881/MC68882 library

Done 2026-12-18: libfp882 (`sys/arch/cmmc68/fp882`, with its own
README) and the kernel's lazy FPU ownership (`cmmc68/fpu_periph.c`;
see "Floating Point" in the top-level README).

libfp882 replaces libgcc's soft-float arithmetic and libm's common
entry points with routines that drive the memory-mapped FPU directly
from user mode. The soft-float ABI and the compiler are unchanged.

**Measured** (`perf.py micro`, same source for both columns, cycles per
call including the call):

| Operation | Soft-float | libfp882 | Ratio |
|---|---:|---:|---:|
| Double add | 1,482 | 457 | 3.2 |
| Double multiply | 5,585 | 476 | 11.7 |
| Double divide | 4,509 | 494 | 9.1 |
| Single add | 1,026 | 266 | 3.9 |
| Single multiply | 2,135 | 266 | 8.0 |
| Single divide | 2,085 | 284 | 7.3 |
| `sqrt` | 12,577 | 297 | 42 |
| `sin` | 93,841 | 438 | 214 |
| `exp` | 85,441 | 495 | 173 |
| `log` | 97,879 | 492 | 199 |
| `atan` | 108,294 | 439 | 247 |
| Dot product, 16 elements, compiled C | 113,376 | 18,641 | 6.1 |
| Dot product, 16 elements, `fp882_dot()` | | 4,243 | 27 |

Other costs:

| What | Cycles |
|---|---:|
| Change of FPU owner (fault, save, load, rerun) | ~8,100 |
| Kernel paths with the FPU attached but unused (`getpid`, fork, exec, pipe) | no change |

How to read these:

- The numbers depend on the emulator's FPU model. It charges each
  instruction the MC68881 manual's execution time, as far as recalled
  (approximate: add 51 FPU clocks, multiply 71, divide 103, `fsqrt`
  107, `fsin` 391, `fetox` 497, plus 14–46 for converting a single or
  double operand), with the FPU at 16 MHz and the CPU at 8 MHz, and no
  wait states on the FPU's bus cycles. The card's schematic has an
  MC68881 and a 16 MHz oscillator. An MC68882 is faster; the model
  uses the same times for both.
- Simple operations are bound by the protocol, not by the FPU: a
  double add spends ~25 cycles in the FPU's adder and the rest moving
  16 bytes in and 8 out through the interface registers and on the
  call itself. That is why add, multiply and divide cost about the
  same, and why `fp882_dot()` (265 cycles per element) beats compiled
  code (1,165 per element): it moves two operands per element instead
  of four and reads one result at the end.
- A change of owner costs four times the ~2K estimated before it was
  built. Saving and loading are ~135 bus accesses to the FPU from C
  (two state frames, FP0–FP7 and the control registers each way), on
  top of the bus error entry and exit. It is paid only when two FPU
  users alternate: a context switch costs ~50K cycles
  (`pipe_roundtrip` / 2), so the worst case adds ~16%. Assembly for the
  save and load loops would cut it; not needed so far.
- Comparisons, negation and conversions between integers and floating
  point stay in software (integer code is faster for the first two).

**Why lazy ownership.** The FPU's register page is user-accessible in
one MMU context at a time, the owner's. Another process that touches
it faults; the kernel saves the owner's state, loads the faulting
process's state and moves the mapping. Nothing is done on a context
switch that does not change the owner. This is chosen for isolation:
with the page open to all FPU users, any process could read another's
values left in `fp0`–`fp7`, change the FPCR for everyone, or write an
arbitrary frame to the restore register. Each process having its own
state also keeps the library simple: no abort on entry, no restartable
sequences, no FPCR load per call. A routine preempted in the middle of
an exchange resumes where it stopped, because the state frame holds
the instruction in progress.

Rejected:

- One page shared by all FPU users, with self-contained calls (abort
  on entry, restartable sequences). No isolation, and ~1K cycles per
  context switch for the sequence lookup.
- Supervisor-only FPU behind a lean trap: isolated, but ~300–450
  cycles more per call, which would double the cost of an add.
- DMA to the FPU: per-call data is 4–16 bytes, and a full register
  save is break-even with the CPU.

Hardware requirements, which the card must meet:

- The FPU's interface registers decode into a 4 KB physical page of
  their own (0xFD6000), with nothing else in it. The MMU maps and
  protects whole pages.
- No supervisor-only decode on the card: the MMU decides who reaches
  the page.
- Recommended: an FPU reset the kernel can trigger from a
  supervisor-only register outside that page, as the sure recovery if
  a restore ever leaves the chip stuck. The kernel does not use one
  yet; it relies on a null restore.

Still to check on the hardware:

- A state save and restore through the interface registers with an
  instruction in progress: which frame the chip gives while it waits
  for an operand, and that restoring it resumes the exchange. The
  emulator's model does this with an idle frame.
- That a null restore always recovers the chip.
- That a command may be written while the previous instruction still
  executes (the library does not wait first; it polls the response
  register after the write, as a 68020 does).
- Wait states on the FPU's bus cycles and the real execution times.

Possible later: link the roots' programs that use floating point with
libfp882 (they would then need the card), more multi-operation
helpers (polynomial evaluation, matrix kernels), and assembly save and
load loops.

## Boot time

Measured 2026-12-21 on commit `c8faa7f963b9`, in a copy of the emulator
that stamps every console character with the CPU cycle count, samples
the PC every 10,000 cycles and logs entries to chosen kernel functions
(exec, fork, exit, mount; counts of faults, `md` reads and system
calls). Times are seconds of an 8 MHz CPU from reset. The emulator
sends console characters in no time; at 38400 baud the real machine
needs about 0.25 s more for the 920 characters of a boot. The result
is the same to the cycle on every run.

### Where 40.6 s to the login prompt go

| From | To | Seconds | What |
|---|---|---:|---|
| 0.00 | 0.65 | 0.65 | Bootloader: kernel checksum |
| 0.65 | 2.21 | 1.56 | Bootloader: wait for a key at the root menu |
| 2.21 | 2.89 | 0.68 | Bootloader: copy `.data`, build page tables |
| 2.89 | 4.05 | 1.16 | Kernel before its banner: UVM page structures for 7.5 MB (`uvm_pagefree`, `memset`) |
| 4.05 | 5.09 | 1.04 | Early init; a quarter of it is building the sysctl tree |
| 5.09 | 15.56 | 10.47 | Crypto self-tests: Keccak 1.3 s, SHA-256 Hash_DRBG 8.2 s, then seeding |
| 15.56 | 18.82 | 3.26 | Autoconfiguration, BLAKE2s self-test (1.0 s), root mount |
| 18.82 | 24.54 | 5.72 | `init` starts (2.3 s) and starts `sh /etc/rc` (3.2 s) |
| 24.54 | 33.25 | 8.71 | `/etc/rc`: three `mount_tmpfs` (0.8 s each), `cp -Rp /etc/dev` (3.5 s), `mkdir`, `chmod` |
| 33.25 | 40.63 | 7.38 | Two gettys, with `ifconfig lo0` and `dev_mkdb` running beside them |

From `init` on, 95% of the time is in the kernel and the profile is
flat: no function has more than 6% (`memcpy`, `memset`, then the
fault, page lookup and lock functions). What counts is how many
things happen. Up to the prompt the boot makes 12 program starts,
874 page faults, 220 reads from the root image and 591 system calls:

| Operation | Cost |
|---|---|
| Page fault on a page already in memory | about 15 ms (120,000 cycles) |
| The same, with the page read from the root image first | about 22 ms more |
| Starting a small program (`mount_tmpfs`: 45 faults) | 0.6 to 0.8 s |
| A system call with a path on tmpfs (`mknod`, `chown`) | 15 to 30 ms |
| An empty Lua script: first start, later starts | 2.35 s, 1.45 s |

### Experiments

Each was built and booted; "login" is the time of the login prompt.
The userland rows use the kernel without self-tests, so their
baseline is 30.23 s. None of them is in the tree.

| Experiment | Login at | Change | Tradeoff |
|---|---:|---:|---|
| Baseline | 40.63 | | |
| **Kernel: no crypto self-tests** (Keccak, Hash_DRBG, BLAKE2s) | 30.23 | -10.40 | The tests guard against a miscompiled or corrupted cipher; they do not make the random numbers any better. A kernel checksum in the bootloader already covers corruption. Three one-line changes in shared code, or an option |
| Kernel: `-O2` instead of `-Os` | 28.39 | -1.84 | Kernel text grows 34%, from 1.05 MB to 1.41 MB, and no longer fits its MRAM slot: the layout has to move and 360 KB of MRAM and kernel address space go. 6% for that is a poor trade |
| Kernel: fault-ahead 7 back, 8 forward (default 3, 4) | 31.14 | +0.91 | 12% fewer faults but each maps more pages; slower |
| Kernel: fault-ahead 1, 2 | 29.77 | -0.46 | 22% more faults, each cheaper. Shared code, small gain |
| Kernel: no fault-ahead | 30.24 | 0 | |
| Root image: 8 KB blocks (now 4 KB) | 29.84 | -0.39 | More space lost to fragments |
| Root image: 16 KB blocks | 29.54 | -0.69 | The same, more so |
| **rc: one program** does the mounts, device nodes, directories and files | 25.41 | -4.82 | A 60-line C program specific to this port in place of ten lines of shell; `/etc/rc` no longer shows what happens. The device nodes still take 2.3 s: 80 system calls at 28 ms |
| rc: no background job (`ifconfig lo0`, `dev_mkdb`) | 27.23 | -3.00 | No loopback address, and `ps` and `login` are slower without the device database: not an option, but it is what the job costs the prompt |
| rc: background job behind `nice -n 20 sh -c` | 28.57 | -1.66 | None; `nice` and `sh` still start at normal priority |
| rc: background job behind `sleep 8` | 28.67 | -1.56 | A fixed delay, and the sleep is one more program start |
| One getty (no login on `ttyd1`) | 28.64 | -1.59 | No second login |
| One getty and no background job | 25.80 | -4.43 | Lower bound for this part: one getty alone needs 3.3 s |
| **Combined**: no self-tests, one rc program that also starts the background job at priority 20 | 22.54 | -18.09 | As the two rows in bold. Loopback, device database and both logins checked afterwards |

Not built, read from the timeline:

- **No wait at the root menu**: 1.56 s. The bootloader could skip the
  wait unless a key is already down, at the price of having to hold a
  key through reset to reach the rescue root.
- **No kernel checksum**: 0.65 s. It is what tells a bad download from
  a kernel bug.
- With both, the combined boot would reach the prompt at about 20.3 s.

### What would take more

- **Mapping the root image's pages instead of copying them.** The
  crunched binary is in MRAM, which the CPU can address directly, yet
  every page of it that a program touches is copied into RAM first.
  The 220 reads of a boot cost about 4.8 s at the 22 ms measured for a
  read (lua's first start against later ones), and every page read
  stays in RAM as a copy. Mapping the MRAM page into the process would
  save most of the time and that RAM. It needs the file system's blocks page aligned in
  the image and a change to how vnode pages are found in shared code
  (NetBSD has no execute-in-place support), so it is a project, not an
  experiment. The gain is an estimate.
- **The remaining 4 s of kernel startup** (page structures, sysctl
  tree, autoconfiguration) is ordinary NetBSD initialisation spread
  over many functions.
- **`init` and the first shell** take 5.7 s, about 1.5 s of it reads
  from the root image. A smaller `init` would have to be a program of
  its own outside the crunched binary; not tried.
- **The clock** takes 9.4% of the CPU at all times (15,017 cycles 50
  times a second), boot included.

### What was done (2026-12-22)

| Change | Login at |
|---|---:|
| Before | 40.63 |
| Crypto self-tests only when the bootloader's `[t]est` key asks | 30.23 |
| `rcinit` in place of the shell steps of `/etc/rc`, with the background work started at priority 20 | 22.44 |
| Initrd checksum in the bootloader on every boot (0.76 s); test boot support in `rcinit` and `/etc/rc`, `fsck_ffs` and `mtree` in the rootfs (0.5 s) | 23.74 |

The timeline now: bootloader 3.6 s, kernel to `init` 5.3 s, `init` and
the rc shell 5.8 s, `rcinit` 4.1 s, gettys 4.9 s.

A test boot (`t` at the bootloader's prompt) reaches the login prompt
at 134 s: the crypto self-tests take 10.4 s, `fsck_ffs -fn` of the
rootfs 7.6 s, and `mtree` 95 s. Of those 95 s, 64 s are the CRC loop
of `mtree` itself, over the 3.6 MB program binary (140 cycles a
byte), and the rest is reading the file. The bootloader's 32-bit sum
of the whole 5 MB rootfs slot took 3.0 s when it was tried there; it
is not used because it only works for a root image in MRAM, and it
does not say which file is bad.

**Tried and taken out: programs run in place from MRAM.** The MRAM
page that holds a file's block was entered into the file's page list
instead of a copy in RAM (a physical segment with page structures but
no free pages for the root image, a hook in `genfs_getpages()`, a page
flag that `uvm_pagefree()` and `uvm_reclaimable()` respect). It worked
and passed every test, with these results:

| | Without | With |
|---|---:|---:|
| Login prompt | 22.44 s | 21.58 s |
| Reads from the root image in a boot | 220 | 19 |
| Free RAM at an idle login, 4.5 MB machine | 1.3 MB | 2.4 MB |
| Users the load test fits | 2 | 4 |
| Lowest free kernel_map in the load test | 268 KB | 152 KB |
| `exec`, `subshell` (cycles) | 4,784,000, 4,216,000 | 4,824,000, 4,224,000 |

The time gained was 0.9 s, not the 4.8 s estimated below: a fault on
an MRAM page still costs what any fault costs, and finding the page
(`VOP_BMAP`) is not free. The gain was 1.1 MB of RAM. It cost 50 lines
in four shared files (`genfs_io.c`, `uvm_page.c`, `uvm_page.h`,
`uvm_pdaemon.c`) and 88 KB of kernel address space, and it only
applies while the root is an image in MRAM. It was removed for the
shared-code cost. Two things learned on the way, for a next attempt:
the pages must not count as reclaimable memory (the first version
hung in the page daemon when RAM ran out), and entering neighbouring
pages as well shortens the boot by a second but makes every fork and
exec 5% slower, because the fault code maps each neighbour it finds.

The experiments and estimates below are as they were written before
these changes.

### Reading

The self-tests are a quarter of the boot and cost nothing to remove
but the tests themselves. The one-program rc is the next largest and
the only other one worth more than two seconds; it trades a readable
script for speed. Compiler flags, fault-ahead and block size are not
worth their costs. Beyond about 20 s the boot is bound by what a page
fault and a program start cost on this CPU, and only mapping MRAM
directly changes that.

## copyin/copyout (2026-12-22)

The port's `copyin` and `copyout` (`cmmc68/copy_cmmc68.s`) replace
the shared ones, which reach user memory with `moves` through a data
register. On this MMU the kernel and the current process are in one
map, and a supervisor access is checked like the user's own except
for the U bit: unmapped pages and writes to read-only pages fault
either way, so copy-on-write and the modified bit work with plain
moves. What had to be added:

- A range check, in place of U: the user's buffer must end at or
  below `VM_MAXUSER_ADDRESS`, or the call fails with EFAULT. Without
  it a program could have the kernel read or write kernel memory.
- In `buserr10`, a supervisor fault on a user address while
  `pcb_onfault` is set is reported to `trap()` as a user data fault,
  so that it is resolved in the process's map (the shared `trap()`
  takes supervisor data faults to `kernel_map`).
- Two preprocessor lines in the shared `copy.s` to leave its
  `copyin`/`copyout` out. `copyinstr`, `copyoutstr` and the
  ufetch/ustore functions are still the shared ones.

The loop is `move.l (a0)+,(a1)+` / `dbf`, not the `movem.l` that was
planned. The MC68010 data sheet gives that pair 22 clocks an
iteration in loop mode (table 7-8), 5.5 cycles per byte, against 4.8
for `movem.l` with twelve registers, which would also need the
registers saved and a second fault handler. The emulator does not
model loop mode: going by `pread_4k`, it charges the 30 clocks of the
two instructions run normally (7.5 per byte, as in the table under
"Bus, DMA and FPU estimates"). So the figures here understate the
real machine.

| Metric | Shared `copy.s` | Port's own | |
|---|---:|---:|---:|
| `pread_4k` | 83,066 | 67,005 | -19% |
| `catkb` | 44,662 | 40,720 | -9% |
| `cpkb` | 17,591 | 16,520 | -6% |
| `pipe_roundtrip` (1 byte) | 97,923 | 98,164 | |
| `getpid` | 2,722 | 2,738 | |
| `exec` | 4,944,000 | 4,960,000 | |

`catkb`, `cpkb` and `exec` were measured on the same root image with
a kernel built both ways; the other "shared" figures are the previous
History row's. (`exec` was 4,784,000 before `fsck_ffs` and `mtree`
made the program binary 147 KB larger.) Small copies gain nothing: a
system call's arguments and a one-byte pipe write are a few
longwords. `test/copytest.c` checks the copies,
the faults and the range check; with the range check removed it fails.
Not checked on hardware: that the MMU really faults a supervisor write
to a read-only page. If it did not, copy-on-write would break under
`copyout`, and `copytest` would show it ("cow parent changed").

### With the kernel in an address space of its own (2026-12-29)

The above was for the first MMU card. On the card with a table for the
kernel alone, a plain move in the kernel cannot reach a process's
memory, the shared `moves` routines came back, and `pread_4k` with
them to 83,000. The port's `copyin` and `copyout` are now in `pmap.c`:
from 256 bytes of a page up they map the process's page into one of
the kernel's scratch slots and copy with `memcpy`, after seeing in the
two tables that neither end can fault; the README's section on the
address spaces has the conditions. The shared routines do the rest
under the names `copyin_moves` and `copyout_moves`.

| Metric | `moves` | Borrowed page | |
|---|---:|---:|---:|
| `pread_4k` | 77,995 | 61,139 | -22% |
| `catkb` | 40,527 | 38,224 | -6% |
| `cpkb` | 12,574 | 11,773 | -6% |
| `pipe_roundtrip` (1 byte) | 93,875 | 94,655 | |
| `getpid` | 2,722 | 2,711 | |

4 KB gains 17,000 cycles, 16.5 a long word. `memcpy` takes 19 a long
word in its `movem` rounds, and looking at the two tables, the scratch
slot and the call are about 1,000 a page, so the `moves` loop (two
instructions and the `dbf`) comes to about 36 in the emulator. That
is derived from these figures, not counted. `test/copytest.c` has the cases where the borrowed page
must not be used (read-only, copy-on-write with the page still shared,
not mapped); it fails on a kernel without the write check.

## Which files are built for speed (2026-12-29)

The kernel is `-Os`; `HOT_CFILES` in `conf/Makefile.cmmc68` names the
files that are `-O2`. The first seventeen came from a profile of
`zfod_fault`. The rest come from a profile of the system workloads:
`perf.py system` with the emulator's instruction log (`-log cpu`)
counted per PC for the instructions executed on a kernel stack, from
reset to the end of the last workload.

- 93.7 million instructions were the kernel's and 26.3 million the
  programs': 78% of this workload is kernel.
- The profile is flat. The seventeen files already at `-O2` had 26%
  of it; assembly (the lock stubs, `copy.s`, `memcpy`, `memset`, the
  64-bit helpers of libgcc) 20%, which no compiler option reaches;
  the largest C file not yet at `-O2` (`radixtree.c`) 3.7%.
- Every C file with 0.5% or more was added: thirty files, 31% of the
  instructions.

Against the whole kernel at `-O2` (a test image with the kernel slot
enlarged from 1,568,768 to 1,830,912 bytes and a bootloader to match;
neither is in the tree):

| | `-Os` + 17 files | `-Os` + 47 files | whole kernel `-O2` |
|---|---:|---:|---:|
| Kernel text, bytes | 1,231,764 | 1,284,996 | 1,604,420 |
| Kernel in MRAM (slot 1,568,768) | 1,304,896 | 1,358,144 | 1,677,632 |
| `clock_tick` | 13,483 | 13,492 | 12,904 |
| `getpid` | 2,711 | 2,605 | 3,351 |
| `fork_exit_wait` | 465,900 | 449,560 | 467,626 |
| `fork_cow8_exit_wait` | 1,065,939 | 1,035,294 | 1,090,909 |
| `fork_exec_exit_wait` | 976,666 | 943,578 | 981,111 |
| `zfod_fault` | 48,806 | 48,056 | 51,840 |
| `pipe_roundtrip` | 94,655 | 93,726 | 95,774 |
| `pread_4k` | 61,139 | 57,823 | 59,986 |
| `boot_to_shell_busy` | 242,880,000 | 225,280,000 | 244,800,000 |
| `exec` | 3,240,000 | 3,080,000 | 3,168,000 |
| `subshell` | 3,512,000 | 3,392,000 | 3,592,000 |
| `shloop` | 205,920 | 204,320 | 205,760 |
| `ls` | 15,008,000 | 14,368,000 | 14,880,000 |
| `ps` | 12,864,000 | 12,256,000 | 12,576,000 |
| `catkb` | 38,224 | 34,900 | 36,362 |
| `cpkb` | 11,773 | 10,311 | 10,712 |
| `user_cpu_avail` | 91.57% | 91.57% | 91.94% |

The list is ahead of the whole kernel everywhere but in the clock
tick and what follows from it (`user_cpu_avail`), for a seventh of the
size. Why the whole kernel is slower than `-Os` in places (`getpid`
by 24%) was not looked into; the system call path's own files are in
the list and are faster there, so it is something outside them.

To repeat the profile: a program between the harness and the emulator
has to count the log, which is some 10 GB (`SIM=` names the emulator
for `emu_run.py`, `EMULOG=cpu` selects the log); `nm` of each object
file in the compile directory maps functions to files. Make does not
notice a changed option: remove the object files of the files added.

## A file saved to a SCSI disk (2026-12-29)

What an editor does to save a 104 KB document on FFS (8 KB blocks, on
`sd0`, default mount): create a temporary file, write it in 8 KB
pieces, `fsync`, `chmod`, rename it over the old one. Measured in the
emulator with a program that does each step alone, medians of seven
rounds, and a profile that charges every cycle to the function it was
spent in (neither is in the tree: the profile needs a change to the
emulator's log). The emulated disk answers at once, so this is CPU
and bus time only; a real disk adds its own.

| Step | Cycles | Of which |
|---|---:|---|
| create | 646,000 | 148,000 the DMA card, 2 writes |
| write, 13 pieces | 5,430,000 | 1,760,000 the DMA card, 7 writes |
| `fsync` | 1,212,000 | 260,000 to 390,000 the DMA card, 3 writes; 290,000 a Keccak round |
| `chmod` | 80,000 | |
| rename over the old file | 2,342,000 | 297,000 the DMA card, 4 writes; was 3,089,000 |
| The save | 9,935,000 | 1.24 s at 8 MHz; was 10,609,000 |
| `stat` | 44,000 | |
| `open` and `close` | 60,000 | |
| read it back, 4 KB pieces | 2,082,000 | 20 cycles a byte |
| `flock` and unlock | 24,000 | |
| `unlink` of 104 KB | 1,623,000 | was 2,464,000 |

Where the time is:

- **The DMA card holds the bus for a quarter of the save.** Data out
  is a dual-address transfer, 14 clocks a byte, because the memory
  cards drive both byte lanes in a read (hw/TODO.md SYS-8 in the
  hardware repository). Data in is single address, 5 clocks. With the
  memory cards fixed, `flags 0x04` on `esp0` makes data out single
  address too and the save loses about 1,600,000 cycles. The CPU does
  nothing meanwhile, interrupts included: a 16 KB write is 29 ms.
  (Since 2027-01-01 data out is single address and there is no flag;
  this table has not been taken again.)
- **The data is written during `write()`, not at `fsync`.** FFS starts
  the write of each `MAXPHYS` (16 KB) as the file passes it, so
  `fsync` finds only the last block, the indirect block and the inode.
  The total is what it has to be: 104 KB of data, and one block
  written twice (the indirect block, at its allocation and again).
- **`ffs_indirtrunc()` was 900,000 cycles** for any file of more than
  96 KB that is removed or replaced, and is 140,000 now (README,
  "Changes to shared files").
- **Entropy.** Every disk transfer is a sample, and a full buffer of
  them is a Keccak round of 290,000 cycles in a soft interrupt, about
  once in twelve transfers. Once a minute while samples arrive the
  pool is consolidated and the generators reseed: 2,600,000 cycles
  (0.3 s) in SHA-256 and Keccak, wherever it lands; one round in the
  profile had it inside the 13 writes. Not changed: it is what the
  kernel's random numbers are made from on a machine with no other
  source. `rndctl -C -d sd0` would stop the disk's samples; `rndctl`
  is not in the MRAM root.
- **The rest is flat**: the page cache's radix tree 6%, copies 9%,
  the clock 8%, locks 4%, and no function but `memcpy` over 3%. `stat`
  and `open` are the same: 44% in name lookup and vnode code, the
  largest function 8%.

Tried and left out:

| | Save | Note |
|---|---:|---|
| `mount -o async` | 8,340,000 | metadata not written in order: a crash can cost the file system |
| `options WAPBL`, `mount -o log` | 12,870,000 | `fsync` flushes the log: 4,400,000; 24 KB of kernel |
| `-O2` for `ffs_inode.c`, `ffs_alloc.c`, `ffs_balloc.c`, `ufs_inode.c`, `ufs_bmap.c`, `vfs_bio.c`, `keccak.c` | 10,560,000 from 11,140,000, one round each | 12 KB; Keccak 291,000 → 280,000 |
| 4 KB pieces instead of 8 KB | write 11,000,000 | every other piece ends in a fragment: 1,350,000 in `scanc` looking for room |

Without `WAPBL` in the kernel, `mount -o log` mounts without a log
and says nothing.

## Serial output, the page daemon, a journal's `fsync` (2026-12-30)

Three things an application with several users at terminals had
measured from outside. Each was reproduced with a small program and
profiled as in the section above (the programs and the profiler are
not in the tree).

### Serial output

2,800 characters of menu text (cursor addresses and words) written to
the console line in four `write()` calls. The emulated line takes a
character at once, so this is what the kernel spends on it:

| Cycles per character | Before | Now |
|---|---:|---:|
| Output processing on (`opost`, the default) | 5,358 | 722 |
| Output processing off (`stty -opost`) | 5,269 | 493 |
| One `write()` of one character | 60,761 | 56,261 |

The MC68681 holds one character, so each is an interrupt, and each
interrupt went through `intr_dispatch()`, two `device_lookup()` calls
under a lock, `getc()` on the output queue and the line discipline's
start routine: 5,200 cycles, of which no single part was more than a
fifth. At 38400 baud a line takes 3,840 characters a second: 20 million
cycles a second of an 8 million cycle processor, so output ran at a
quarter of the line's speed with nothing left for anybody else.

Now the interrupt sends the next character of a run that
`duartstart()` set up, in 290 cycles (`duart_fastintr`, `locore.s`);
the queue and the line discipline are touched once per run. A line at
full speed takes 14% of the processor at 38400 and 3.5% at 9600. Two
smaller things on the way: the chip's interrupt status is masked with
what is enabled (the idle channel's transmitter-ready bit made every
interrupt look like two), and `intr_dispatch()` reads the packed
interrupt frame by words (every interrupt, 140 cycles).

With output processing on, every escape character goes through
`ttyoutput()` by itself, which is the 230 cycles between the two rows:
a full-screen program should switch `OPOST` off. A `write()` costs
56,000 cycles before its first character (the file, vnode and device
layers, three time stamps): one `write()` per screen update, not one
per field.

### The page daemon

With the page cache full (a 6 MB file read on the 7.5 MB machine), a
program takes 300 pages of memory one at a time and notes how long
each took:

| | Before | Now |
|---|---:|---:|
| Longest wait for one page | 1,080 ms | 60 to 140 ms |
| All 300 pages | 4.15 s | 2.9 s |

A scan of the daemon freed pages until there were four times the free
target (168 pages here, from 32), and for each file page it called the
pager (`genfs_putpages()` for one page: 50,000 cycles, most of it
looking through the file's page tree), with `uvm_availmem()` summing
sixty 64-bit counters once per page on top (5,300 cycles). The daemon
is a kernel thread, so nothing else ran for that second.

Now a page that is known to be clean is freed in the scan itself, the
counters are copied instead of summed (one processor), and a scan stops at the
target (`options UVMPD_FREETARG_SHIFT=0`). What is left is 20 to 30
pages at about 30,000 cycles each per run; why a run is that many
pages and not ten was not looked into.

### `fsync` of a journal

A file that gets 300 bytes appended and is then synced, on FFS with
8 KB blocks, default mount:

| Per record | Cycles |
|---|---:|
| `write()` of 300 bytes at the end, no sync | 140,000 |
| the same and `fsync()` | 1,040,000 |
| the same and `fdatasync()` | 880,000 |
| file opened `O_DSYNC`, `write()` at the end | 470,000 |
| file written to its full size once, opened `O_DSYNC`, `write()` in place | 500,000 to 530,000 |

`fsync()` is two writes to the disk, the 8 KB block of the data and
the 8 KB block of the inode: 230,000 cycles in which the DMA card has
the bus (14 clocks a byte going out, see the section above), 50,000
per command in the SCSI driver, and the rest spread over the page and
file system code with no part above 4%. `fdatasync()` writes the
inode as well on FFS without a log. `O_DSYNC` leaves the inode for
later, so appending that way is half the cost, but the new length is
not on the disk when `write()` returns; in a file that already has
its length nothing is missing, which is the last row. The append
itself is dear because the file's last fragment is moved to a larger
one each time.

### The entropy pool

Every disk transfer was a sample for the entropy pool. Twelve samples
filled it and it was stirred, one Keccak permutation: 290,000 cycles
(36 ms) in a soft interrupt. Once a minute, if samples had come in,
the kernel gathered them into its main pool and every generator
reseeded: 2,570,000 cycles (320 ms). That is upstream's design ("at
most once a minute, so there's negligible performance cost") and does
not depend on whether the kernel has the entropy it wants: an image
with the build's seed (see `mkmram.py`) and one without measured the
same. The samples are credited no bits of entropy.

`options RND_NO_COLLECT_DEVICES` (`kern_entropy.c`, in the config)
attaches every source that only has the times and values of its
events to give with collection off: disks, tapes, terminals. Seeds,
writes to `/dev/random` and a hardware generator are not affected,
and `rndctl -c` turns a source on again. Over 110 s of file system
work:

| | Collecting | Off |
|---|---:|---:|
| Kernel time in entropy and generator code | 1.8% | 0.07% |
| Longest stretch of it | 2,570,000 cycles | 42,000 |
| Saving a 104 KB file (median) | 9,760,000 | 9,530,000 |

What the pool has is then the image's seed and nothing after it.

## History

Add a row whenever a change is meant to affect performance, or when a
regression is found. Use the numbers from `perf.py`.

| Date | Commit | Change | clock_tick | getpid | fork_exit_wait | zfod_fault | exec | boot_to_shell_busy |
|---|---|---|---:|---:|---:|---:|---:|---:|
| 2026-12-16 | `dc8b46e995b3` | Baseline (move to 11.99.11, GCC 14) | 33,239\* | 2,816 | 614,736 | 71,785 | 4,632,000 | 195,200,000 |
| 2026-12-17 | `560400b96df6` | Suite only: measure after the boot background; soft-float and libm tests | 18,819 | 2,803 | 604,745 | 71,875 | 4,624,000 | 195,040,000 |
| 2026-12-18 | uncommitted | MC68881/MC68882: libfp882 and lazy FPU ownership. Kernel numbers within the suite's resolution of the row above (same with and without the card); double add 1,482 → 457, `sin` 93,841 → 438 with libfp882 | 19,158 | 2,816 | 620,350 | 71,428 | 4,672,000 | 195,520,000 |
| 2026-12-19 | `cc0d3032a547` | Rev 2 MMU (no-execute), RAM probe, calibrated `delay()`, one-screen boot, maintenance pass. Kernel paths unchanged. Boot does more: a second getty (ttyd1), `/dev` copied into a tmpfs (20 nodes, about 4.5 s), the ChaCha and BLAKE2s self-tests again (about 1 s), and `dev_mkdb` left running at the lowest priority (2.5 to 6.6 s of CPU, different every boot; it is counted in the boot figure here because the harness logs in at once). Power-on to login prompt 41.6 s. `ps ax` is 35,712,000 until the device database exists. `cat` to `/dev/null` 36,184 → 46,231 per KB since `/dev` became a tmpfs | 18,371 | 2,804 | 625,964 | 72,500 | 4,720,000 | 268,320,000 |
| 2026-12-19 | `53b54ac57b0f` | Timer control 0x21 → 0xA1 (the old value never interrupts on a real MC68230) and preload one lower, so a tick is exactly 160,000 cycles instead of 160,032. Measured on the emulator with the corrected PI/T and MFP models, so not strictly comparable with the rows above | 17,732 | 2,792 | 621,333 | 71,875 | 4,696,000 | 267,520,000 |
| 2026-12-19 | `53b54ac57b0f` | The PI/T counter is the timecounter (250 kHz) instead of the tick count, so time has 4 us resolution. Each tick and each context switch now reads the counter. Same emulator as the row above | 19,323 | 2,830 | 629,614 | 72,767 | 4,704,000 | 269,920,000 |
| 2026-12-19 | `3b6be92b737f` | Tick cost: `tc_windup()` every fifth tick (`TC_TICK=5`), 68010 `atomic_*` operations and `__udivdi3`, no yield when nothing else is runnable. `user_cpu_avail` 87.93% → 92.50% | 12,009 | 2,678 | 598,819 | 69,031 | 4,480,000 | 256,640,000 |
| 2026-12-21 | `e4fdbfa2c2b1` | Kernel VA 8 MB → 4 MB (user 7 MB → 11 MB), `ARG_MAX` 64 KB, 8 UBC windows instead of 32, `NPROC` 40. fork costs 4.6% more: a new context has 2,816 user PTEs to clear instead of 1,792. The UBC windows cost under 1%: `catkb` 44,745 with 8 windows, 44,330 with 32 (same kernel otherwise); `cpkb` 25,983 and 26,052. `pread_4k` 82,050, `pipe_roundtrip` 96,866 | 12,222 | 2,698 | 626,385 | 69,046 | 4,512,000 | 259,200,000 |
| 2026-12-21 | `c8faa7f963b9` | IPv4, loopback, SLIP and PPP in the kernel; the rootfs crunchbin grows from 2.4 MB to 3.4 MB (12 more programs). The tick costs 23% more: the protocol timers now call TCP and IP. exec costs 6% more with the larger binary (`ls` 16,896,000, `ps` 15,456,000). Boot is 15% busier: two more device nodes, `ifconfig lo0` in the background, the larger binary. Free RAM at an idle login is about 300 KB lower (kernel about 90 KB; the rest was not broken down, and includes page cache of the larger binary). `cpkb` is not comparable: the binary no longer fits the 1 MB `/tmp`, so the copy stops early (18,129). `catkb` 44,463, `pread_4k` 82,937, `pipe_roundtrip` 97,422 | 15,017 | 2,744 | 632,714 | 69,781 | 4,768,000 | 297,120,000 |
| 2026-12-22 | `c1ebdc535d36` | Crypto self-tests only on the bootloader's `[t]est` key (10.4 s of boot). `rcinit` replaces the shell steps of `/etc/rc` (7.8 s of boot). Login prompt 40.6 s → 22.4 s after reset. Kernel paths unchanged: `ls` 16,864,000, `ps` 15,392,000, `catkb` 44,732, `cpkb` 18,078, `pread_4k` 83,066, `pipe_roundtrip` 97,923 | 14,599 | 2,722 | 635,368 | 69,671 | 4,784,000 | 270,240,000 |
| 2026-12-22 | `aa6b743bc62a` | Bootloader checks the initrd checksum on every boot (0.76 s). Test boot: `rcinit` reports it, `/etc/rc` runs `/etc/rc.test` (`fsck_ffs`, `mtree`). Login prompt 23.7 s after reset, 134 s on a test boot. Only the boot was measured | | | | | | |
| 2026-12-22 | (this commit) | Port's own `copyin`/`copyout` with plain moves in place of `moves`: `pread_4k` 83,066 → 67,005, `catkb` 44,662 → 40,720, `cpkb` 17,591 → 16,520. `exec` and `boot_to_shell_busy` are higher than two rows up because the program binary grew by `fsck_ffs` and `mtree` (exec 4,944,000 with the old copy routines and the same binary). `ls` 17,248,000, `ps` 15,712,000, `pipe_roundtrip` 98,164 | 14,482 | 2,738 | 638,482 | 70,109 | 4,960,000 | 273,280,000 |
| 2026-12-28 | (this commit) | No kernel path was meant to change since the row above except what went in with the SCSI, Ethernet and card-scan work, whose rows were not taken; this is where the suite stands. The clock is the first serial card's timer when there is no PI/T card (`clock_tick` 15,519 that way; the time of day then moves in 20 ms steps). DMA card with the page map: a transfer's pages are closed when it is over, 16 KB SCSI reads 263 → 255 KB/s. `ls` 16,768,000, `ps` 14,848,000, `catkb` 40,748, `cpkb` 14,727, `pread_4k` 67,585, `pipe_roundtrip` 98,402 | 15,588 | 2,732 | 636,654 | 70,031 | 3,928,000 | 294,720,000 |
| 2026-12-29 | `5fcfebbfe4c0` | The MMU card with the 28-bit physical address: the kernel in an address space of its own (context 0), hardware referenced and modified bits, the shared `moves` `copyin`/`copyout` again. fork is 15% cheaper (not broken down; a new context no longer gets the kernel's entries copied into it, and pages are no longer write-protected to catch the first write); what is copied to or from a process costs more: `pread_4k` 67,585 → 83,396, `catkb` 40,748 → 44,753, `cpkb` 14,727 → 15,913. `zfod_fault` is 6% higher (not broken down). `ls` 16,832,000, `ps` 15,456,000, `pipe_roundtrip` 97,891, `fork_cow8_exit_wait` 1,278,814, `fork_exec_exit_wait` 1,163,733, `subshell` 4,288,000, `shloop` 206,560, `user_cpu_avail` 90.82%. Measured on the committed kernel, in the emulator with the prefetch fix (`07119c7`) | 14,684 | 2,720 | 541,575 | 74,089 | 4,048,000 | 293,760,000 |
| 2026-12-29 | `d35040358fba` | Page fault path. A profile of `zfod_fault` (the emulator's instruction log, 48,700 faults) had 39% of the instructions in `memset` clearing the page, 11% each in `uvm_fault`, the page allocator and pmap, 9% in locks. Four changes: `memset` clears 96 bytes a round with `movem` (22 cycles a long word → 10) and the forward block copy does the same (21 → 19), in libc as well; `rw_enter`/`rw_exit`/`rw_tryenter` fast paths next to the mutex ones; eighteen files of the fault, lock, pool and clock paths built `-O2` (28 KB more text). Not broken down by change. `fork_cow8_exit_wait` 1,278,814 → 1,066,181, `fork_exec_exit_wait` 1,163,733 → 982,270, `pipe_roundtrip` 97,891 → 93,875, `pread_4k` 83,396 → 77,995, `ls` 14,912,000, `ps` 12,832,000, `subshell` 3,512,000, `shloop` 204,320, `catkb` 40,527, `cpkb` 12,574, `user_cpu_avail` 91.65% | 13,372 | 2,722 | 465,846 | 48,579 | 3,224,000 | 243,520,000 |
| 2026-12-29 | `bd0b31eb5b50` | `copyin`/`copyout` through a borrowed page: from 256 bytes of a page up, the process's page is mapped into a scratch slot of the kernel's table and copied with `memcpy` (19 cycles a long word) instead of with `moves`, where its entry and the kernel's end show that nothing can fault; the rest as before. `pread_4k` 77,995 → 61,139, `catkb` 40,527 → 38,224, `cpkb` 12,574 → 11,773. Small copies are unchanged: `pipe_roundtrip` 94,655, `fork_cow8_exit_wait` 1,065,939, `fork_exec_exit_wait` 976,666, `ls` 15,008,000, `ps` 12,864,000, `subshell` 3,512,000, `shloop` 205,920, `user_cpu_avail` 91.57% | 13,483 | 2,711 | 465,900 | 48,806 | 3,240,000 | 242,880,000 |
| 2026-12-29 | `9288552f24e5` | Thirty more files at `-O2`, chosen from a profile of the system workloads ("Which files are built for speed"); kernel text 1,231,764 → 1,284,996 bytes. `fork_cow8_exit_wait` 1,035,294, `fork_exec_exit_wait` 943,578, `pipe_roundtrip` 93,726, `pread_4k` 57,823, `subshell` 3,392,000, `shloop` 204,320, `ls` 14,368,000, `ps` 12,256,000, `catkb` 34,900, `cpkb` 10,311, `user_cpu_avail` 91.57% | 13,492 | 2,605 | 449,560 | 48,056 | 3,080,000 | 225,280,000 |
| 2026-12-29 | `4acca3193c7f` | The MMU card lost its Referenced and Modified bits; the pmap keeps them from faults (README, "Referenced and modified"). No metric moves by more than 1.5%: `fork_cow8_exit_wait` 1,031,058, `fork_exec_exit_wait` 941,684, `pipe_roundtrip` 92,691, `pread_4k` 57,628, `subshell` 3,416,000, `shloop` 204,960, `ls` 14,240,000, `ps` 12,256,000, `catkb` 35,120, `cpkb` 10,251, `user_cpu_avail` 91.71%. Under paging (`pagetest.py`: 6,628 pages to swap) the pmap settles 13,557 faults of its own | 13,261 | 2,604 | 449,558 | 47,704 | 3,096,000 | 225,600,000 |
| 2026-12-29 | (this commit) | A pmap has a list of its own mappings, and exit, exec and a stolen context remove them from it instead of walking the table (`pmap_remove_all()`). `copyout` of a file read tries the borrowed page again after 16 bytes with `moves` have brought the kernel's window in. `ffs_indirtrunc()` no longer does 64-bit arithmetic for pointers that are not set ("A file saved to a SCSI disk"). `fork_cow8_exit_wait` 1,001,371, `fork_exec_exit_wait` 883,317, `subshell` 3,048,000, `ls` 13,952,000, `ps` 11,840,000, `catkb` 35,120 → 32,597, `cpkb` 10,251 → 9,330, `pipe_roundtrip` 93,074, `pread_4k` 57,788, `shloop` 205,120, `user_cpu_avail` 91.54% | 13,529 | 2,593 | 417,253 | 48,352 | 2,776,000 | 222,400,000 |

\* Measured while the boot background was still running, so it
counted that work as clock cost. Not comparable with later rows.
| 2026-12-30 | (this commit) | Serial output sent from the interrupt (5,300 → 500 cycles a character), the interrupt frame read by words, the page daemon frees clean file pages itself and in short runs (longest wait 1,080 → 60 to 140 ms): see "Serial output, the page daemon, a journal's `fsync`". `fork_cow8_exit_wait` and `fork_exec_exit_wait` not re-read; `pipe_roundtrip` 93,822, `pread_4k` 57,915, `ls` 13,824,000, `ps` 11,776,000, `subshell` 3,032,000, `catkb` 32,377, `cpkb` 9,210 | 13,011 | 2,592 | 417,060 | 48,386 | 2,744,000 | 218,400,000 |
| 2026-12-30 | (this commit) | An entropy seed from the build machine in every image; no entropy samples from disks, tapes and terminals (`RND_NO_COLLECT_DEVICES`): the 36 ms stir every dozen disk transfers and the 320 ms reseed once a minute are gone. Only the file-save figures were taken (see "The entropy pool") | | | | | | |
| 2027-01-02 | (this commit) | `tc_windup()` every tick again (`TC_TICK=5` removed): with the cached time up to 100 ms old, one `poll()` in 25 returned up to 100 ms early. `clock_tick` 13,303 → 17,626, `user_cpu_avail` 91.68% → 88.98%, system calls, fork and pipes 3 to 4% slower, the shell workloads 2 to 3% |
