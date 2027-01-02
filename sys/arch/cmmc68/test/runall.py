#!/usr/bin/env python3
"""
cmmc68 regression: every test at once, one table.  See README.md.

  runall.py [-b] [-k name[,name...]] [-j n] [image]

image   the full MRAM image (default obj/image/cmmc68-mram.bin of the
        tree this script is in).
-b      build the unit test images first (mktest.sh, in the build
        container: docker exec netbsd_m68k_builder, see BUILDING.md).
        Without it the ones in obj/ut are run as they are; build them
        again after every kernel build, they carry the kernel.
-k      only the tests named (as in the first column of the table).
-j n    at most n tests at a time (default: all of them).

Each test is its own emulator, one host thread, so the whole takes as
long as the longest (pagetest, 4.5 minutes).  The tests do not get in
each other's way: their files are in temporary directories, and the two
with a fixed UDP port (montest, netboottest) have different ones.
Output of every test is kept in a directory named at the end; the exit
status is 0 when all passed.

Environment: SIM (the emulator), as for the tests themselves.
"""
import concurrent.futures, getopt, os, re, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "../../../../.."))
UT = os.path.join(ROOT, "obj/ut")
CONTAINER = "netbsd_m68k_builder"

# Unit tests, run as init: the exit status that means pass, and what
# the script answers on the console ('regex=>reply', emu_run.py).
UNITS = [
    ("pmaptest", lambda n: n < 200, []),
    ("memtest",  lambda n: n == 103, []),
    ("kmemtest", lambda n: n == 77, []),
    ("nxtest",   lambda n: n == 66, []),
    ("mmutest",  lambda n: n == 99, []),
    ("copytest", lambda n: n == 44, []),
    ("strtest",  lambda n: n == 73, []),
    ("tctest",   lambda n: n == 55, []),
    ("polltest", lambda n: n == 61, []),
    ("fputest",  lambda n: n == 88, []),
    ("contest",  lambda n: n == ord("x"), ["type: =>x\r"]),
]

# Tests of the full image: name, script, emulator options (SIMARGS)
DEVICE = [
    ("fdtest",      "fdtest.py",      None),
    ("scsitest",    "scsitest.py",    None),
    ("ethtest",     "ethtest.py",     None),
    ("nettest",     "nettest.py",     None),
    ("nettest-4",   "nettest.py",     "-duart2 -duart3 -duart4"),
    ("ttytest",     "ttytest.py",     None),
    ("montest",     "montest.py",     None),
    ("netboottest", "netboottest.py", None),
    ("pagetest",    "pagetest.py",    None),
    ("multiuser",   "multiuser.py",   None),
]


def run(name, argv, env, log, judge):
    t0 = time.time()
    with open(log, "wb") as f:
        rc = subprocess.call(argv, cwd=HERE, env=env, stdout=f,
                             stderr=subprocess.STDOUT,
                             stdin=subprocess.DEVNULL)
    out = open(log, "rb").read().decode(errors="replace").replace("\0", "")
    ok, note = judge(rc, out)
    return name, ok, time.time() - t0, note


def unit(name, passes, script, logdir):
    image = os.path.join(UT, name, "cmmc68-mram.bin")
    if not os.path.exists(image):
        return lambda: (name, False, 0.0, "not built: %s (use -b)" % image)

    def judge(rc, out):
        m = re.search(r"init died \(signal (\d+), exit (\d+)\)", out)
        if not m:
            return False, "init did not exit"
        sig, code = int(m.group(1)), int(m.group(2))
        return sig == 0 and passes(code), "exit %d" % code + (
            ", signal %d" % sig if sig else "")
    env = dict(os.environ, EXIT_ON="init died")
    argv = [sys.executable, "emu_run.py", image, "900"] + script
    return lambda: run(name, argv, env, os.path.join(logdir, name), judge)


def device(name, script, simargs, image, logdir):
    def judge(rc, out):
        fails = re.findall(r"^(\S+)\s+FAIL", out, re.M)
        ok = rc == 0 and "RESULT: PASS" in out and not fails
        if ok:
            return True, ""
        last = out.strip().splitlines()[-1:] or [""]
        return False, ("failed: " + " ".join(fails)) if fails else last[0][:60]
    env = dict(os.environ)
    if simargs:
        env["SIMARGS"] = simargs
    argv = [sys.executable, script, image]
    return lambda: run(name, argv, env, os.path.join(logdir, name), judge)


def build_units():
    cmd = ("cd /usr/src/sys/arch/cmmc68/test && for t in %s; do "
           "TOOLDIR=/usr/tools/bin ./mktest.sh $t.c "
           "/usr/obj/sys/arch/cmmc68/compile/CMMC68 /usr/obj/ut/$t "
           ">/tmp/mktest-$t.log 2>&1 || { echo mktest $t failed; "
           "tail -5 /tmp/mktest-$t.log; }; done"
           % " ".join(u[0] for u in UNITS))
    out = subprocess.run(["docker", "exec", CONTAINER, "sh", "-c", cmd],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if out.returncode != 0 or out.stdout.strip():
        sys.exit("building the unit tests:\n" + out.stdout.decode())


def main():
    try:
        opts, args = getopt.getopt(sys.argv[1:], "bk:j:")
    except getopt.GetoptError:
        sys.exit(__doc__)
    opts = dict(opts)
    if len(args) > 1:
        sys.exit(__doc__)
    image = os.path.abspath(args[0]) if args else os.path.join(
        ROOT, "obj/image/cmmc68-mram.bin")
    if not os.path.exists(image):
        sys.exit("no image: " + image)
    only = set(opts["-k"].split(",")) if "-k" in opts else None
    if "-b" in opts:
        build_units()
    logdir = tempfile.mkdtemp(prefix="cmmc68-runall-")
    jobs = [unit(n, p, s, logdir) for n, p, s in UNITS]
    jobs += [device(n, s, a, image, logdir) for n, s, a in DEVICE]
    names = [u[0] for u in UNITS] + [d[0] for d in DEVICE]
    if only:
        unknown = only - set(names)
        if unknown:
            sys.exit("no such test: " + " ".join(sorted(unknown)))
        jobs = [j for j, n in zip(jobs, names) if n in only]
    t0 = time.time()
    results = {}
    with concurrent.futures.ThreadPoolExecutor(
            max_workers=int(opts.get("-j", len(jobs)))) as pool:
        for fut in concurrent.futures.as_completed(
                [pool.submit(j) for j in jobs]):
            name, ok, secs, note = fut.result()
            results[name] = ok
            print("%-12s %s %6.1f s  %s" % (name, "ok  " if ok else "FAIL",
                                            secs, note))
            sys.stdout.flush()
    bad = sorted(n for n, ok in results.items() if not ok)
    print("%d of %d passed in %.0f s; output in %s" % (
        len(results) - len(bad), len(results), time.time() - t0, logdir))
    if bad:
        print("FAILED: " + " ".join(bad))
    print("RESULT: %s" % ("FAIL" if bad else "PASS"))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
