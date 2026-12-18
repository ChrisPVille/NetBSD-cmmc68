#!/usr/bin/env python3
"""
cmmc68 performance suite driver.  See PERFORMANCE.md.

  perf.py micro  <mram image built by mktest.sh from perftest.c>
  perf.py system <full mram image with the rootfs as default root>

Prints one markdown table row per metric, in CPU cycles.  Both modes boot
the image in the emulator through emu_run.py.

micro:  perftest.c runs as init and prints its own cycle counts.
system: logs in on the console and times shell workloads with
        kern.cp_time: one clock tick is PIT_CLK_HZ / stathz cycles (the PI/T
        runs from the CPU clock), so tick deltas are cycle counts.  An
        empty window (two back-to-back sysctls) is subtracted from every
        measurement.  Each window should be >= 100 ticks to keep the
        tick quantisation near 1%.
"""
import os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PIT_CLK_HZ = 8000000            # pitreg.h

def emu(image, secs, script, exit_on):
    env = dict(os.environ, EXIT_ON=exit_on)
    p = subprocess.run([sys.executable, os.path.join(HERE, "emu_run.py"),
                        image, str(secs)] + script,
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return p.stdout.decode(errors="replace").replace("\0", "")

def micro(image):
    out = emu(image, 600, [], r"PERF (done|FAILED)|panic")
    rows = []
    for line in out.splitlines():
        m = re.match(r"PERF (\S+) (\d+) (\d+) (\d+)\s*$", line.strip())
        if m:
            name, per, n, tot = m.group(1), int(m.group(2)), int(m.group(3)), int(m.group(4))
            if name == "user_cpu_avail_x10000":
                rows.append((name.replace("_x10000", ""), "%.2f%%" % (per / 100.0),
                             "%d loop iterations, %d cycles" % (n, tot)))
            elif name == "clock_tick":
                rows.append((name, str(per), "%d ticks, %d cycles taken" % (n, tot)))
            elif name == "boot_background":
                rows.append((name, str(per), "beyond steady state in %d 1 s spin "
                             "windows (%d cycles) before measuring" % (n, tot)))
            elif name.startswith(("sf_", "lm_", "fp_", "fm_")):
                rows.append((name, str(per), "user CPU cycles per op, clock share "
                             "and loop removed; %d ops" % n))
            else:
                rows.append((name, str(per), "%d ops, %d cycles" % (n, tot)))
    if not re.search(r"PERF done", out):
        print(out[-3000:], file=sys.stderr)
        sys.exit("perftest did not finish")
    return rows

CP = "$(sysctl -n kern.cp_time)"

def window(tag, body):
    return "a=%s; %s; b=%s; echo PERF_%s $a / $b\\r" % (CP, body, CP, tag)

# (tag, description, repetitions, shell body)
SYSTEM = [
    ("BASE", "empty window (subtracted)", 1, ":"),
    ("EXEC", "exec of a crunched program (/bin/echo -n)", 20,
     "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do /bin/echo -n; done"),
    ("SUBSHELL", "fork of the shell, ( : )", 20,
     "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do ( : ); done"),
    ("SHLOOP", "shell loop iteration (builtins only)", 1000,
     "i=0; while [ $i -lt 1000 ]; do i=$((i+1)); done"),
    ("LS", "ls -l /bin (70 entries) to /dev/null", 5,
     "for i in 1 2 3 4 5; do ls -l /bin >/dev/null; done"),
    ("PS", "ps ax to /dev/null", 5,
     "for i in 1 2 3 4 5; do ps ax >/dev/null; done"),
    ("CATKB", "cat of the crunched binary from md(4), per KB", None,
     "cat /bin/sh >/dev/null; cat /bin/sh >/dev/null"),
    ("CPKB", "cp of the crunched binary into tmpfs, per KB", None,
     "cp /bin/sh /tmp/perf.x; rm /tmp/perf.x; cp /bin/sh /tmp/perf.x; rm /tmp/perf.x"),
]

def ticks(s):
    return [int(x) for x in re.findall(r"\d+", s)]

def system(image):
    script = ["login: =>root\\r", "assword:=>root\\r",
              "# =>sysctl -n kern.clockrate; echo PERF_BOOT %s; "
              "echo PERF_SIZE $(wc -c </bin/sh)\\r" % CP]
    for tag, _, _, body in SYSTEM:
        script.append("# =>" + window(tag, body))
    script.append("# =>echo PERF_END\\r")
    out = emu(image, 3000, script, r"\nPERF_END|panic")
    m = re.search(r"stathz = (\d+)", out)
    if not m:
        print(out[-3000:], file=sys.stderr)
        sys.exit("no kern.clockrate output")
    cyc_tick = PIT_CLK_HZ // int(m.group(1))
    boot = ticks(re.search(r"\nPERF_BOOT ([^\r\n]*)", out).group(1))
    size = int(re.search(r"\nPERF_SIZE (\d+)", out).group(1))
    win = {}
    for tag in [t[0] for t in SYSTEM]:
        a, b = re.search(r"\nPERF_%s ([^/\r\n]*)/([^\r\n]*)" % tag, out).groups()
        a, b = ticks(a), ticks(b)
        win[tag] = (sum(b) - sum(a), b[-1] - a[-1])     # total, idle
    rows = [("boot_to_shell_busy", str((sum(boot) - boot[-1]) * cyc_tick),
             "non-idle cycles from clock start to the first shell command "
             "(idle time waits on the harness, so it is not counted)")]
    base = win["BASE"][0]
    for tag, desc, reps, _ in SYSTEM[1:]:
        tot, idle = win[tag]
        net = (tot - base) * cyc_tick
        if reps is None:
            per = net * 1024 // (2 * size)
        else:
            per = net // reps
        rows.append((tag.lower(), str(per),
                     "%s; window %d ticks, %d idle" % (desc, tot, idle)))
    rows.append(("base_window", str(base * cyc_tick), "two sysctl execs, subtracted above"))
    return rows

def main():
    if len(sys.argv) != 3 or sys.argv[1] not in ("micro", "system"):
        sys.exit(__doc__)
    rows = micro(sys.argv[2]) if sys.argv[1] == "micro" else system(sys.argv[2])
    print("| Metric | Cycles | Notes |")
    print("|---|---:|---|")
    for r in rows:
        print("| `%s` | %s | %s |" % r)

if __name__ == "__main__":
    main()
