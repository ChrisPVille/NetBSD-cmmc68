# libfp882: MC68882 library for the CMMC-68

A static library that does floating-point arithmetic on the FPU card's
MC68882 (or MC68881), for programs built with the ordinary soft-float
compiler. It works on bare metal and under NetBSD/cmmc68.

The 68010 has no coprocessor interface, so the 68882 is a memory-mapped
peripheral. Each routine writes a command and its operands to the
68882's interface registers and reads the result back. Nothing traps
and the compiler is unchanged: the library defines the functions that
soft-float code already calls (`__adddf3`, `sqrt`, `sin`, ...), so
linking it ahead of libm and libgcc is all it takes.

The library is named for the MC68882 but drives an MC68881 the same
way. Measured on the CMMC-68 simulator's MC68881 (16 MHz FPU, 8 MHz
CPU), in CPU cycles per call:

| | Soft-float | libfp882 |
|---|---:|---:|
| Double add / multiply / divide | 1,482 / 5,585 / 4,509 | 457 / 476 / 494 |
| Single add / multiply / divide | 1,026 / 2,135 / 2,085 | 266 / 266 / 284 |
| `sqrt` | 12,577 | 297 |
| `sin` / `exp` / `log` / `atan` | 85,000–108,000 | 440–500 |
| 16-element dot product | 113,376 | 4,243 with `fp882_dot()` |

## What it provides

| Group | Functions | How |
|---|---|---|
| Arithmetic | `__adddf3` `__subdf3` `__muldf3` `__divdf3` and the `sf3` versions | 68882 |
| Math, double | `sqrt` `sin` `cos` `tan` `asin` `acos` `atan` `sinh` `cosh` `tanh` `atanh` `exp` `expm1` `exp2` `log` `log10` `log2` `log1p` `rint` `trunc` `fmod` `remainder` | 68882 |
| Math, single | the same names with an `f` suffix | 68882 |
| Negation, comparison | `__negdf2` `__cmpdf2` `__eqdf2` `__nedf2` `__ltdf2` `__ledf2` `__gtdf2` `__gedf2` and the `sf2` versions | integer code |
| Control | `fp882_init` `fp882_getcr` `fp882_setcr` `fp882_getsr` `fp882_setsr` | 68882 |
| Helpers | `fp882_dot` (dot product with the sum kept in the 68882) | 68882 |

Negation and the comparisons do not use the 68882: integer code is
faster for them. They are in the library because libgcc keeps its own
in the same objects as its add, subtract, multiply and divide. Defining
all of them here keeps those objects out of the link, so there are no
duplicate symbols.

Everything else stays with libgcc and libm: conversions
(`__floatsidf`, `__fixdfsi`, `__extendsfdf2`, ...), `pow`, `atan2`,
`floor`, `ceil` and the rest. Those that compute with doubles get
faster anyway, because their arithmetic now goes to the 68882.

Each function is its own object, so a program gets only what it calls.

## Building

GNU make and an m68k GCC. The default toolchain prefix is `m68k-elf-`,
the one the CMMC-68 examples use.

```sh
make                                   # build/libfp882.a
make CROSS=/path/to/bin/m68010--netbsdelf-     # NetBSD toolchain
make BUILD=/some/dir                   # objects and library elsewhere
make FP882_BASE=0xFD6000               # register address (the default; 0xFFF000 for NetBSD)
make OMIT="sqrt sqrtf"                 # leave functions out
make clean
```

The NetBSD toolchain is in the tree's tool directory
(`obj/tooldir.*/bin`) after `build.sh tools`.

## Using it

Link `libfp882.a` **before** libm and libgcc. Compile as usual: no
special flags, no header for the standard functions.

### Bare metal

A program built like the examples in the CMMC-68 hardware repository
adds the library to its link and calls `fp882_init()` once at startup:

```make
CFLAGS       += -I/path/to/fp882
EXTRA_LDLIBS  = /path/to/fp882/build/libfp882.a -lm -lc -lgcc
```

```c
#include "fp882.h"

int main(void)
{
	fp882_init();           /* reset the 68882, load the FPCR */
	double x = sqrt(2.0);   /* runs on the 68882 */
	...
}
```

`examples/fpu_test` in the hardware repository is a complete program of
this kind, built against that repository's copy of the library
(`examples/libfp882`): it prints two results on DUART channel A and
runs the self-test.

```sh
cd /path/to/cmmc-68/examples/fpu_test
make                                   # fpu_test.bin and .srec
../../emu/cmmc-68/build/sim -log none fpu_test.bin
```

Load it on the hardware as any other example (`lo` and the `.srec`
file, or `send_srec.py`).

Bare-metal rules:

- The 68882's registers must be reachable at `FP882_BASE`. The
  monitor's loader and the simulator turn the MMU on and map
  only the ranges in the bootloader header, and the common header does
  not list the FPU card. So the example maps the page itself, with one
  write to the MMU's page table before `fp882_init()`; do the same, or
  add the range to your own header.
- The library keeps no state of its own, but the 68882 does. An
  interrupt handler must not do floating point unless it saves and
  restores the 68882 around it, because it may have interrupted a
  routine half way through its exchange with the 68882. Programs that
  switch between tasks have the same duty (NetBSD does this for its
  processes; see below).

### NetBSD/cmmc68

Build the library with the NetBSD toolchain and put it first:

```sh
m68010--netbsdelf-gcc -static -o prog prog.c /path/to/libfp882.a -lm
```

A NetBSD process has the 68882's registers at 0xFFF000, the page above
its address space, not at the card's address: the I/O space is the
kernel's. `fp882reg.h` chooses that `FP882_BASE` when the compiler
defines `__NetBSD__`, so the same `make` builds the right library with
either toolchain, and a library built for one does not work on the
other.

No setup call is needed. The kernel gives every process (every LWP) a
68882 state of its own, starting from a reset 68882 with the library's
FPCR, and switches states when another process touches the FPU. The
first access by a process, and each change of owner, costs a fault of
about 8,100 cycles; between them a process uses the 68882 at full speed. Signal
handlers may use floating point. `fork` copies the state to the child,
`exec` resets it.

On a machine without the FPU card the first floating-point operation
of such a program ends it with SIGBUS, so a program linked with the
library needs the card. `dmesg` shows `fpu0: MC68882` when the kernel
found it.

The kernel side is `sys/arch/cmmc68/cmmc68/fpu_periph.c`.

## Behavior

- **Rounding.** `fp882_init()` and the NetBSD kernel load FPCR =
  `FP882_FPCR_DEFAULT`: round to nearest, results rounded to double.
  With that, add, subtract, multiply, divide and `sqrt` give exactly
  the IEEE 754 double result, and the single versions exactly the
  single result. Do not set the precision to extended: results would
  be rounded twice.
- **Rounding mode and flags.** `fp882_setcr()` changes the rounding
  mode (`FP882_FPCR_RN`, `RZ`, `RM`, `RP`, together with
  `FP882_FPCR_PD`). `fp882_getsr()` returns the FPSR, whose low byte
  has the accrued exception flags (`FP882_FPSR_ADZ` and so on);
  `fp882_setsr(0)` clears them. `<fenv.h>` is not connected to these.
- **Exceptions stay disabled.** Never set an enable bit in the FPCR
  (`FP882_FPCR_ENABLES`). The routines do not service a "take
  exception" response from the 68882. Invalid operations return NaN
  and division by zero returns infinity, as IEEE 754 specifies for
  disabled exceptions.
- **errno** is not set by the math functions.
- **Very small results.** A result in the denormal range of double is
  rounded twice (once to 53 bits, once when stored), so it can differ
  from the IEEE result in the last bit.
- **Transcendental functions** are the 68882's, accurate to its
  extended precision before the final rounding to double or single.
- **Registers.** The routines use FP0, and `fp882_dot` also FP1.
  FP2-FP7 are never touched.

## Writing more routines

`fp882reg.h` has the register offsets, command encodings and response
values; `fp882asm.h` has the three macros every routine uses. An
instruction is one exchange:

1. Write the command word to the command register (`FPCMD`).
2. Read the response register until it is not `FP882_RESP_BUSY`
   (`FPWAIT`). The 68882 answers busy while an earlier instruction is
   still executing.
3. Write the operand to the operand register, or read the result from
   it, 32 bits at a time, high long first.

`dyadic.S` and `monadic.S` are the templates behind most of the
library. `dot.S` shows what a routine gains by keeping values in the
68882 between instructions: it loads two operands per element instead
of four, and stores once.

## Files

| File | Contents |
|---|---|
| `fp882.h` | C declarations for the control functions and helpers |
| `fp882reg.h` | Registers, responses, commands, FPCR/FPSR bits (C and assembly; the NetBSD kernel includes it too) |
| `fp882asm.h` | Assembly macros |
| `dyadic.S`, `monadic.S` | Templates, built once per function |
| `neg.S`, `cmpdf.c`, `cmpsf.c` | Negation and comparisons |
| `ctl.S`, `dot.S` | Control registers, dot product |
| `test/selftest.c` | Self-test, shared by the bare-metal example and the NetBSD kernel test |

## Testing

- `examples/fpu_test` in the hardware repository runs the self-test on bare metal (in the simulator or on
  the hardware) and ends with `fp882 selftest: all passed`.
- `sys/arch/cmmc68/test/fputest.c` runs the same self-test as a NetBSD
  process, then checks the kernel: isolation between processes and
  threads, a change of owner in the middle of an instruction, signal
  handlers, `fork` and `exec`.
- `sys/arch/cmmc68/test/perftest.c` measures the routines in CPU cycles
  next to soft-float (see `test/PERFORMANCE.md`).

## Still to check on the hardware

The library and the kernel have run only against the simulator's
model of the chip (as an MC68881 and as an MC68882). On the real card,
check:

- that the chip accepts a new command while the previous instruction
  still executes, and without a final read of the response register
  after a result has been read (the routines write the next command at
  once and then poll the response register);
- the wait states the card adds, and the instruction timings behind
  the cycle counts;
- for NetBSD, a state save and restore through the interface registers
  with an instruction in progress.

## Two copies

The library is kept in two places with identical sources: here, and in
the CMMC-68 hardware repository at `examples/libfp882`, next to the
bare-metal programs (its example there is `examples/fpu_test`). Change
both together. To compare them:

```sh
diff -r -x build -x .gitignore -x README.md \
    . /path/to/cmmc-68/examples/libfp882
```
