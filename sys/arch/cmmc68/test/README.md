# cmmc68 kernel test harness

## All of it at once

```sh
./runall.py -b          # build the unit test images, then run everything
./runall.py             # the same with the unit test images as they are
./runall.py -k fdtest,scsitest
```

`runall.py` starts every unit test below (as init, through
`emu_run.py`) and every test of the full image at the same time and
prints a line for each as it ends, then `RESULT: PASS` or the names
that failed; the exit status says the same. Each test is one emulator
and one host thread, so the whole takes as long as the longest:
5 minutes (`pagetest.py`), against 11.5 minutes one after the other
(2027-01-02, 21 tests). `-b` builds the unit tests in the build
container (`BUILDING.md`); they carry the kernel, so build them again
after every kernel build. `perf.py` is not part of it: it measures and
has no verdict.


These are freestanding tests that run as `/sbin/init`, plus a script that
drives the emulator. They test the kernel without depending on libc or
the userland ABI. Every test reports its result through its exit code,
which shows up in the kernel's `panic: init died (signal 0, exit N)`.

| File | Purpose |
|------|---------|
| `emu_run.py` | Boots an image in `sim -pty`, prints console output from channel A, and can send scripted input. `BOOTKEY=t` (or `i`, `s`) in the environment sends a key for the bootloader's menu before the menu is up, which is the only way to hit it: the emulator runs faster than real time |
| `mktest.sh` | Compiles a test into a 512 KB FFS root and wraps it in an MRAM image. For `perftest.c` it also builds `/sbin/fptest`, linked with libm and libgcc from the distribution build, and `/sbin/fptest882`, linked with libfp882 (`../fp882`, built with GNU make) ahead of them. A test that includes `fp882.h` is linked with libfp882 and its self-test |
| `pmaptest.c` | fork/COW/context-steal stress test. Exit N < 200 = pass, where N = children forked in round 1 (it should stop at NPROC - 3) |
| `memtest.c` | Out-of-memory test: a child maps anonymous memory until the kernel kills it, three times. Exit 103 = pass |
| `kmemtest.c` | `/dev/mem` and `/dev/kmem` access checks: the kernel image (from rodata on: text is not in `/dev/kmem`) and RAM can be read, kernel rodata cannot be written, and device space, the monitor ROM and unmapped addresses are refused. `mktest.sh` passes it the address of a kernel `.data` word. Exit 77 = pass |
| `nxtest.c` | No-execute test: children call a two-byte function placed in `.data`, on the stack and in mmap'd memory with and without `PROT_EXEC`, including permission added and removed with `mprotect`. Exit 66 = pass. |
| `mmutest.c` | What the MMU card gives the port: fixed mappings from 64 KB to the page under the stack, at addresses the kernel uses for itself, and 12 MB in one piece; the stack at the top of the 16 MB; SIGSEGV on page 0; and `tas` (a read and a write in one bus cycle) on a page first read, on one written before it was mapped again (no fault of the pmap's own for Modified: `pmap_soft_faults`, which `mktest.sh` gives the test the address of), on a page never touched and on a copy-on-write page. Exit 99 = pass
| `copytest.c` | `copyin`/`copyout` test (the shared `moves` routines of `m68k/m68k/copy.s`, and the port's copy through a borrowed page for 256 bytes of a page and more, each with small and large copies), through a pipe and `/dev/kmem`: data at every alignment of source and destination; faults that must be resolved (pages never touched, copy-on-write after fork, from the child and from the parent while the child still shares the pages); faults that must fail with EFAULT and change nothing (read-only page, program text, unmapped page); and the two address spaces (an address the kernel has mapped and the process has not is refused, a page of the process at the address of kernel text is the process's, a buffer that runs past the end of user space or wraps is refused). Exit 44 = pass |
| `strtest.c` | `memset`, `memcpy` and `memmove` as the kernel has them in libkern, which are the sources libc uses (`common/lib/libc/arch/m68k/string`), against byte loops: every alignment of destination and source, lengths on both sides of each path (bytes, long words, eight long words, the 96-byte `movem` rounds from 256 bytes), the bytes on either side untouched, both directions of overlap. Exit 73 = passed |
| `tctest.c` | PI/T timecounter test: the monotonic clock read 20,000 times across several hundred ticks never steps back, moves in steps far shorter than a tick, and times a loop of known length correctly. Exit 55 = pass |
| `polltest.c` | `poll()` does not return early: 400 waits of 200 ms on eight pipes that never become readable, each begun at another phase of the clock and timed with `clock_gettime()`. None may be shorter than 180 ms. Exit 61; passes (2027-01-02, shortest 205 ms; with the cached time updated every fifth tick 16 of 400 were 126 to 129 ms) |
| `perftest.c` | Kernel microbenchmarks in CPU cycles (boot background, clock tick, syscall, fork, exec, faults, pipes, reads), then soft-float and libm costs from `/sbin/fptest` and the same operations on the MC68882 from `/sbin/fptest882`. Exit 99 = finished. See `PERFORMANCE.md` |
| `fputest.c` | MC68882 test: libfp882's self-test, then per-LWP FPU state in the kernel (two processes alternating, a change of owner in the middle of an instruction, signal handlers, fork, exec, threads) and the cost of a change of owner. Exit 88 = pass; exit 89 = no FPU card (a child's first access ended in SIGBUS) |
| `perf.py` | Performance suite driver: `perf.py micro` runs perftest, `perf.py system` times shell workloads on the rootfs |
| `PERFORMANCE.md` | How the suite measures cycles, the baseline, and the history of results |
| `multiuser.py` | Multi-user load test on the full root image: logs in on both DUART channels and loads the machine until it reaches a limit (users running loops and pipelines, sleeping processes, memory), recording free kernel VA, free RAM and response time at each step, and checks that both logins answer afterwards. See "Load test" below |
| `ethtest.py` | Ethernet test on the full root image: `le0` against a network that is the script. See "Ethernet test" below |
| `netboottest.py` | The monitor's `boot net` loads the image by BOOTP and TFTP and NetBSD comes up. See "Network boot test" below |
| `montest.py` | The ROM monitor's debugger on a running NetBSD: boots over the network through the monitor, then stops the machine with Ctrl-C on the monitor's console, once idle in the kernel and once in a process. Each time the monitor must report the MMU as the kernel set it (it finds that out from the card), give a backtrace with the calls disassembled (the kernel's text is in MMU context 1 only, a process in its own context), show the text with `st:` and no page in context 0, leave no mark of a breakpoint in the page's entry, and NetBSD must answer after `go` |
| `pagetest.py` | Paging: the full root image with 3 MB of RAM and a SCSI disk to swap on. `awk` builds an array larger than the RAM and reads every element twice, twice over; the sum must be right, pages must have gone to swap and come back, and the pmap must have taken its own faults for Referenced and Modified (the card keeps neither; `KERNEL` names the kernel's ELF file for the counter's address). The only test in which the page daemon runs |
| `ttytest.py` | Serial output on the full root image: 300 numbered lines and a 6000-character block arrive whole and in order, with and without output processing; Ctrl-S stops the output and Ctrl-Q lets it go on with nothing lost; Ctrl-C flushes it. For the driver's transmit path, which sends from the tty's queue in the interrupt It runs the emulator with `-realtime`: the stop and flush steps send a key while the machine prints, and at the emulator's full speed everything is out before the key arrives |
| `scsitest.py` | SCSI test on the full root image, with the emulator's SCSI card, disks, a CD-ROM drive and a tape drive. See "SCSI test" below |
| `nettest.py` | Serial networking test on the full root image: loopback, dialling a simulated AT modem with `chat`, `tip`, PPP and SLIP against a peer in the script. See "Network test" below |
| `fdtest.py` | Floppy disk test on the full root image, with the emulator's floppy card and disk images: formats, raw and file system data, and the timing the driver owes the drive. See "Floppy disk test" below |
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
./mktest.sh copytest.c /path/to/compile/CMMC68 /tmp/cp
EXIT_ON='init died' ./emu_run.py /tmp/cp/cmmc68-mram.bin 200
```

`emu_run.py image seconds ['regex=>reply' ...]`. Environment variables:

- `SIM`: emulator binary (default `~/git/cmmc-68/emu/cmmc-68/build/sim`).
  `emu_run.py` passes the emulator no options of its own; a two-line
  script that adds some and is named here does, for example
  `-slot pit=FDC000 -slot fpu=FDE000 -slot duart=FD1000` to see the
  cards found in other slots (`tctest.c`, `fputest.c`, `copytest.c`
  and `mmutest.c` pass that way, 2027-01-01)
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

The load of that shell is then without a parent, in no shell's job
table, and may hold all the memory there is, so that `ps` cannot be
run to find it. The test therefore keeps the process ID the shell
printed for every job it started (each job is a process group) and
stops the load with the shell's builtin `kill` on those, from the
second login. Until 2026-12-23 it looked for the orphans with
`ps | awk`, which the kernel killed in turn, and the test failed about
every other run: whenever a login shell had been among the processes
killed in the "processes" phase.

The emulator has 3 MB more RAM than the standard machine, so the test
first pins 3 MB in a tmpfs (`BALLAST_KB`). The whole run takes about six
minutes. Results with the 4 MB kernel VA, `NPROC=40`, networking in
the kernel, the 3.6 MB crunchbin with its startup variables on one
page (`crunch.ldscript`) and `ifconfig` as a binary of its own
(2026-12-23, two runs):

| | Result |
|---|---|
| Idle, two logins | 464 KB kernel_map and 1044 KB kmem free; 1.2 MB of RAM free; probe 6 s |
| users | 3 users (22 to 25 processes): probe 97 to 104 s. With 4 (30 to 33 processes) the probe takes 160 to 176 s and the phase stops at its 120 s limit |
| processes | fork fails at 34 sleeping processes, with the table full (39 processes) and 330 to 400 KB of RAM still free; the statistics can be read all the way |
| memory | 32 holders were started; then the process table was full |
| Kernel VA, lowest | 200 KB kernel_map, 368 KB kmem (with the Ethernet driver in the kernel, which took 36 KB of kernel_map) |
| After each phase | both logins answer; free RAM returns to about 0.65 MB of the 1.2 MB at the start (the rest is page cache) |
| Killed by the kernel | nothing |

So with the standard 4.5 MB of RAM and small processes the process
table is now the limit, and kernel VA still is not. The "memory"
phase does not get to its limit any more: a holder takes longer to
fill its 128 KB than the test waits before it starts the next one,
and the table is full first.

With the new MMU card (16 MB for the kernel, its text in a context of
its own), a 5 MB kmem arena and the process limit sized from RAM (58
here; 2026-12-29): 9.2 MB of kernel_map and 4.1 MB of kmem are free at
the idle start and never less than 8.7 and 3.2 MB; 3 users inside the
probe limit as before (4: 123 s); fork fails at 52 sleeping processes
(57 in the table) with 68 KB of RAM free, so RAM and the table now run
out together; the memory phase stops at 48 holders with the table
full. Nothing was killed. With `-sdram` and `BALLAST_KB=0` (limit 250)
fork fails at 202 sleeping processes and neither RAM nor kernel VA is
short.

Before the layout change (eight runs on 2026-12-23) RAM ran out
first: 2 users, 20 KB free at 24 sleeping processes, the statistics
unreadable from 32, and the kernel killed processes in every run,
login shells among them one to nine times (it kills whatever faults
next, see "Out of memory" in the top-level README).

Before networking and the larger crunchbin (commit `e4fdbfa2c2b1`) the
machine had 1.6 MB free at the start of this test, and 3 users ran
with a probe time of 106 s.

## Network test

```sh
./nettest.py /path/to/obj/image/cmmc68-mram.bin
```

`nettest.py` needs the full root image. It logs in on the console and
is itself the far end of one other serial line of the machine:

| Step | What the machine does | What the script does |
|---|---|---|
| loopback | `ping 127.0.0.1` | |
| modem | `chat` sends `ATZ` and `ATDT5551234` and waits for `OK` and `CONNECT` | answers like a Hayes modem |
| tip | `tip` to the line, `ATI`, `~.` | answers `OK` |
| ppp | `pppd` dials with `chat`, then brings up `ppp0` and pings the peer three times | modem, then LCP and IPCP (it refuses field compression, header compression and name server options), then ICMP echo replies |
| slip | `ifconfig sl0 create`, `slattach`, `ifconfig`, three pings | ICMP echo replies in SLIP framing |

The line is `ttyd2`, the first channel of a second serial card, when
the emulator has one (`SIMARGS=-duart2`), which it shows by announcing
a `DUART2 Channel A` PTY. Without it the
test uses `ttyd1` and stops the getty that runs on it. SLIP is last
because `slattach` leaves the line in the SLIP discipline for as long
as anything has it open, and on `ttyd1` the stopped getty does.

All five steps pass on both lines (2027-01-01, the second card found
by its identifier; also with the first card in another slot,
`SIMARGS="-duart2 -slot duart=FD2000"`). A ping takes about
220 ms over SLIP and 330 ms over PPP at 38400 baud in the emulator,
which polls its PTYs; the 84-byte packet alone is 22 ms each way.

Notes:

- The emulator serves the first 4 KB of the image as the "monitor ROM".
  The bootloader detects that it is running from a copy outside MRAM and
  falls back to image base 0.
- The emulator runs faster than real time unless given `-realtime`.

## Ethernet test

```
./ethtest.py /path/to/obj/image/cmmc68-mram.bin
```

`ethtest.py` boots the full root image with the emulator's Ethernet
card (`-ethnet <port>`: every frame is a UDP datagram to and from
that port) and is the only other station on that network: it answers
ARP and pings, pings the machine itself, echoes UDP, and has just
enough TCP to send a file to `nc` on the machine and take it back.
About two minutes.

| Step | What must happen |
|---|---|
| attach | `le0` exists, with the station address and 10baseT |
| rc.net | `/etc/rc.net`, the boot's network script, run on files the test wrote (`NETCONF=/tmp/net`): address, default route and host name are set, an interface that does not exist is skipped without a message; and the boot itself configured nothing |
| arp | the machine resolves the script's address and gets 3 pings answered; `ifconfig` says `status: active` |
| ping-in | the machine answers the script's ARP request and 12 pings of 0 to 1472 bytes (the largest frame), payload compared |
| flood | 60 pings sent at once, more than the 32 receive buffers: at least 30 come back, none wrong, and the interface works afterwards |
| udp | a datagram to the script's echo port comes back (`nc -u`) |
| tcp-in, tcp-out | `TCP_KB` (256) of random data to a file on the machine and back; the script compares what returns with what it sent |
| address | `ifconfig le0 link ... active`: frames carry the new address, the old one is not answered |
| filter | a frame to another station and one to a multicast group nobody joined do not reach the driver |
| downup | no answer while the interface is down; pings both ways after `up` |
| dma | with a DMA card: more than 500 blocks were copied by it and more than 100 pieces by the CPU (`vmstat -e`). `SIMARGS="-dmac none"` runs the whole test with the CPU copying |
| errors | no output errors, no kernel messages from `le0`, no frame under 60 bytes on the wire, and no `VIOLATION` from the emulator's model (things a real LANCE would not forgive: see `dev_eth.c`) |
| nolink | a second boot with `-eth` (no cable): `status: no carrier`, a ping that fails without hanging, and "no link" in the kernel log once, not per frame |

| two | a third boot with two cards (`-ethnet`, `-ethnet2`), each on a network of its own: `le0` and `le1` have their addresses, 16 pings sent to both at the same time all come back right, 96 KB goes each way over TCP on both at once, and no frame appears on the wrong network |
| second | a fourth boot with a card at the second address only: it is `le0` and works |

All pass (2026-12-23), with and without the DMA card. The emulator normally runs many times faster
than the machine, so the times the test prints are only the
machine's with `SIMARGS=-realtime`; then: 512 KB in 12 s in either
direction (42 KB/s).

The nolink step needs the emulator's model to report loss of carrier
(LCAR) for a frame sent without a link, which it does since
2026-12-23.

## Network boot test

```
./netboottest.py /path/to/obj/image/cmmc68-mram.bin
```

Runs the monitor ROM (`MONITOR`, by default `monitor/bin/monitor.bin`
of the hardware repository) in the emulator with the MMU and the
Ethernet card, and the emulator's `tools/netboot_server.py` as the
BOOTP and TFTP server with the image as its boot file. It types
`boot net` at the monitor (on the MFP's line) and watches NetBSD's
console (DUART channel A). About 20 seconds.

| Step | What must happen |
|---|---|
| load | the monitor loads the body and prints its size from the header (`BH_BODY_SIZE`, offset 0x030), which must be the file's length less the 512-byte header |
| loader | our bootloader finds the kernel intact (checksum) |
| boot | the login prompt |
| system | `le0` attached with its link up, after the monitor had the card, and root is the image's root file system |
| model | no `VIOLATION` from the emulator's Ethernet model |

Passes (2026-12-23). The image is 7.5 MB, all of which goes over
TFTP in 512-byte blocks to address 0, where it runs; the monitor
needed a fix for that address (it took 0 for "no image").

The body offset and size (header version 2, offsets 0x02C and 0x030)
are what the monitor's `boot fd` and `boot scsi` load by; `mkmram.py`
writes them. The monitor and the emulator refuse a version 1 image. Those two have not been tried with
this image: it is 6.5 MB, a floppy disk holds 1 MB.

## SCSI test

```sh
./scsitest.py /path/to/obj/image/cmmc68-mram.bin
```

`scsitest.py` boots the full root image with the emulator's SCSI card
(`-scsi<id> <file>[,options]`) and makes its own disk images, an ISO
9660 image (it needs `mkisofs`, `genisoimage` or `xorriso` on the
host; without one the `cdrom` step is skipped) and an empty tape. The
root stays in MRAM throughout. It ends with `RESULT: PASS` or `FAIL`
and takes about 25 minutes. `STEPS=raw,tape` runs a selection, `KEEP=1`
keeps the images, `SIM=` names another emulator, and
`SIMARGS="-dmac none"` runs every step on a machine without the DMA
card (all data by the CPU).

`SIMARGS="-pit none"` (`FDARGS` for `fdtest.py`) runs a test on a
machine without the PI/T card, whose clock is then `duart0`'s timer;
`scsitest.py`, `ethtest.py` and `fdtest.py` pass that way, also
together with `-dmac none` (2026-12-28). `tctest.c` needs the PI/T.

The SCSI and floppy drivers move data out of memory by single-address
DMA, which needs memory cards that drive one byte lane in a byte read
(`hw/TODO.md` SYS-8 in the hardware repository). The emulator's memory
cards are those since 2027-01-01; an emulator built before that writes
wrong data and says `VIOLATION`, at the tests' `model` and `timing`
steps.

The emulator's DMA card is revision I, with the page map and page flags:
`dmac0` says "page map" as it attaches and moves every transfer as one
block through its windows. `SIMARGS="-dmac c"` (`FDARGS` for `fdtest.py`)
gives the card of revision C, without the map. The SCSI, floppy and
Ethernet tests pass either way.

| Step | Checks |
|------|--------|
| attach | `esp0`, `sd0` and `cd0` attach, one logical unit each, data by DMA |
| raw | 48 KB written to the raw disk in 512 byte, 3 KB and 20 KB blocks (more than `MAXPHYS`), compared in the image file; written by the script, read back in the guest |
| label | `disklabel` writes a label with a file system and a swap partition; the kernel reads it back |
| ffs | `newfs`, files copied, unmount, `fsck_ffs`, mount again, files the same |
| swap | `swapctl -a /dev/sd0b` |
| cdrom | an ISO 9660 image with Rock Ridge names: a text file and 300 KB of data by checksum |
| tools | `scsictl identify`, `scsictl scan` |
| errors | a disk with an unreadable block gives an I/O error there and works before it; a device that takes the bus and says nothing times out and is reset away, and the other devices attach |
| pio | `raw` and `ffs` again without a DMA card: data by the CPU |
| nocable | the DMA card present and the SCSI card's DMA link not cabled to it (`-scsidma none`): the driver notices at the first transfer, without a time-out, says so and goes on by the CPU; `raw` |
| linkfail | the link comes off in the middle of a 16 KB read (`-scsidmafail 20000`): the driver finishes that read by the CPU from where the DMA card stopped, the data is the same, nothing times out; `raw` |
| disc | two disks that disconnect before their data and in the middle of it: `raw`, then both read at once (over 400 disconnections and reselections) |
| sync | a disk that agrees to synchronous transfers is given them (offset 8, 4 MB/s) and one that doesn't is not; `raw` |
| tape | two `tar` archives on one tape, the second found with `mt fsf`; the script reads the emulator's tape file (SIMH `.tap`) and finds both archives and a file's contents; 100 KB in fixed 512 byte blocks, which the tape file must show as 200 records; `dump` of the file system `ffs` made and `restore -t` |
| model | the emulator reported no violation of the chip's rules (a command with the wrong number of bytes, a data phase with a synchronous offset the device did not agree to, selecting a device that is disconnected) |

The emulator's devices have their data ready at once, so these two
steps go through the check at the start of a transfer. The check two
seconds into one (for a request that comes later) was run once by
hand, with the first check compiled out: both cases recovered the
same way.

Not covered: a selection that loses to a reselection (the emulator
does it, the test's timing has not produced one), parity errors, and
a real bus: the emulator's devices answer at once and never negotiate
on their own.

## Floppy disk test

```sh
./fdtest.py /path/to/obj/image/cmmc68-mram.bin
```

`fdtest.py` needs the full root image and an emulator with the floppy
card (`-fd0`) and the DMA card. It makes its disk images in a
temporary directory, boots four times and logs in on the console. The
steps up to "timing" are run twice: with the DMA card (`dma:`) and
without it (`pio:`, the emulator's `-dmac none`).

| Step | What it checks |
|---|---|
| attach | `fdc0`, `fd0` and `fd1` are found, and `fdc0` says `data by DMA, channel 0` or `data by programmed I/O` as it should |
| fm-read | a single density disk (26 x 128, FM) in drive 1 is recognised and read |
| format | `fdformat` of a blank disk in drive 0, 154 tracks, each verified |
| raw | what was read from drive 1 is written to the raw device of drive 0 and read back; the script then finds it in the disk image, equal to what it put on the single density disk |
| ffs | `newfs`, mount, copy 300 KB, unmount, `fsck_ffs`, mount, `diff` |
| formats | partitions `b`, `e`, `f` and `g`: two cylinders formatted, written and read back, and read again through `a` |
| timing | the emulator reports no command that came before the head load time was over, within 100 us of a change of side, or a change of side or drive within 590 us of a write, and the driver printed no error. With DMA also: the channel reported no error, and of the commands for several sectors at most one in fifty failed (ended with an error, or ended so late by the driver that the WD2793 had begun the next sector; the bytes lost are that sector's) (see "Data transfer by DMA" in the top-level README) |
| protect | another boot: a write protected disk is read, and a write fails with EROFS and leaves the image alone |
| empty | a drive without a disk fails with ENODEV |
| nocable | another boot, with the DMA card and the floppy card's DMA link not cabled to it (`-fddma none`): the driver says that the channel does not get the requests, and reads the disk by programmed I/O |

`FDARGS` in the environment adds emulator options. With
`FDARGS="-fdload 80"` the drives need 80 ms of head load and the
driver still waits 50: the test must then fail at "timing", which is
how to check that the emulator is watching.

All seventeen steps pass (2027-01-01, disk writes by single-address
DMA for the first time). The test takes a minute.
Without DMA one sector read in twenty is read twice (see `fdc.c`);
the "timing" line says how many bytes that was. With DMA it says how
many blocks the channel moved and how many commands for several
sectors there were.

