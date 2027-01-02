#!/usr/bin/env python3
"""
cmmc68 serial networking test.  See README.md.

  nettest.py <full mram image with the rootfs as default root>

Boots the image in the emulator, logs in on the console and uses one
other serial line of the machine, whose far end is this script:

  loopback  ping 127.0.0.1
  tip       tip(1) to the line, an "AT" command and its answer
  modem     chat(8) dials: the script answers "AT" commands like a
            Hayes modem (OK, CONNECT)
  ppp       pppd(8) dials with chat, then negotiates LCP and IPCP with
            the script, which answers pings in PPP
  slip      slattach(8) and ifconfig; the script answers pings in SLIP

The line is ttyd2, the first channel of a second serial card, when the
emulator has one (it then announces "DUART2 Channel A"); otherwise it is
ttyd1, after stopping the getty that /etc/ttys runs there.

Exit status 0 means every step passed.

Environment: SIM (emulator binary), VERBOSE=1 (echo the console and
the traffic on the line).
"""
import termios
import os, re, select, struct, subprocess, sys, time, tty

VERBOSE = os.environ.get("VERBOSE")
SIM = os.environ.get("SIM") or os.path.expanduser(
    "~/git/cmmc-68/emu/cmmc-68/build/sim")

SLIP_US, SLIP_PEER = "10.0.0.1", "10.0.0.2"
PPP_US, PPP_PEER = "10.0.1.1", "10.0.1.2"


def ip(s):
    return bytes(int(x) for x in s.split("."))


def cksum(data):
    if len(data) & 1:
        data += b"\0"
    s = sum(struct.unpack(">%dH" % (len(data) // 2), data))
    while s >> 16:
        s = (s & 0xffff) + (s >> 16)
    return (~s) & 0xffff


def echo_reply(pkt):
    """The answer to an ICMP echo request, or None."""
    if len(pkt) < 28 or pkt[0] >> 4 != 4 or pkt[9] != 1:
        return None
    hl = (pkt[0] & 15) * 4
    icmp = bytearray(pkt[hl:])
    if icmp[0] != 8:
        return None
    icmp[0] = 0
    icmp[2:4] = b"\0\0"
    icmp[2:4] = struct.pack(">H", cksum(bytes(icmp)))
    hdr = bytearray(pkt[:hl])
    hdr[12:16], hdr[16:20] = pkt[16:20], pkt[12:16]
    return bytes(hdr) + bytes(icmp)


def fcs16(data):
    fcs = 0xffff
    for b in data:
        fcs ^= b
        for _ in range(8):
            fcs = (fcs >> 1) ^ 0x8408 if fcs & 1 else fcs >> 1
    return fcs ^ 0xffff


class Peer:
    """The far end of the serial line: a modem, then SLIP or PPP."""

    def __init__(self, fd):
        self.fd = fd
        self.mode = None
        self.after_connect = None
        self.buf = b""
        self.pings = 0
        self.at_seen = []
        self.ppp_up = False
        self.requested = set()  # protocols our Configure-Request is out for
        self.log = []

    def become(self, mode, after_connect=None):
        self.mode, self.after_connect = mode, after_connect
        self.buf = b""
        self.at_seen, self.pings, self.requested = [], 0, set()

    def write(self, data):
        os.write(self.fd, data)

    def feed(self, data):
        if VERBOSE:
            sys.stderr.write("line< %r\n" % data)
        self.buf += data
        getattr(self, "do_" + (self.mode or "none"))()

    def do_none(self):
        self.buf = b""

    # -- Hayes modem ---------------------------------------------------
    def do_modem(self):
        while b"\r" in self.buf:
            line, self.buf = self.buf.split(b"\r", 1)
            line = line.strip().upper()
            if not line.startswith(b"AT"):
                continue
            if VERBOSE:
                sys.stderr.write("modem: %r\n" % line)
            self.at_seen.append(line.decode(errors="replace"))
            if line.startswith(b"ATD"):
                self.write(b"\r\nCONNECT 38400\r\n")
                self.mode = self.after_connect
                self.buf = b""
                return
            self.write(b"\r\nOK\r\n")

    # -- SLIP ----------------------------------------------------------
    def do_slip(self):
        while b"\xc0" in self.buf:
            frame, self.buf = self.buf.split(b"\xc0", 1)
            frame = frame.replace(b"\xdb\xdc", b"\xc0").replace(
                b"\xdb\xdd", b"\xdb")
            reply = echo_reply(frame)
            if reply:
                self.pings += 1
                self.write(b"\xc0" + reply.replace(b"\xdb", b"\xdb\xdd")
                           .replace(b"\xc0", b"\xdb\xdc") + b"\xc0")

    # -- PPP -----------------------------------------------------------
    def ppp_send(self, proto, payload):
        raw = b"\xff\x03" + struct.pack(">H", proto) + payload
        raw += struct.pack("<H", fcs16(raw))
        out = bytearray(b"\x7e")
        for b in raw:
            if b < 0x20 or b in (0x7d, 0x7e):
                out += bytes((0x7d, b ^ 0x20))
            else:
                out.append(b)
        out.append(0x7e)
        self.write(bytes(out))

    def cp_send(self, proto, code, ident, data=b""):
        self.ppp_send(proto, struct.pack(">BBH", code, ident, len(data) + 4)
                      + data)

    def ppp_request(self, proto):
        """Our own Configure-Request, once: the line loses nothing, and
        a second one would make the other side start over."""
        if proto in self.requested:
            return
        self.requested.add(proto)
        if proto == 0xc021:
            self.cp_send(proto, 1, 1)
        else:
            self.cp_send(proto, 1, 1, b"\x03\x06" + ip(PPP_PEER))

    def do_ppp(self):
        while b"\x7e" in self.buf:
            frame, self.buf = self.buf.split(b"\x7e", 1)
            raw = bytearray()
            esc = False
            for b in frame:
                if esc:
                    raw.append(b ^ 0x20)
                    esc = False
                elif b == 0x7d:
                    esc = True
                else:
                    raw.append(b)
            if len(raw) < 6 or fcs16(bytes(raw[:-2])) != struct.unpack(
                    "<H", raw[-2:])[0]:
                continue
            raw = bytes(raw[:-2])
            if raw[:2] == b"\xff\x03":
                raw = raw[2:]
            proto, data = struct.unpack(">H", raw[:2])[0], raw[2:]
            self.ppp_frame(proto, data)

    def ppp_frame(self, proto, data):
        if proto == 0x0021:
            reply = echo_reply(data)
            if reply:
                self.pings += 1
                self.ppp_send(0x0021, reply)
            return
        if proto not in (0xc021, 0x8021):
            # LCP Protocol-Reject
            self.cp_send(0xc021, 8, 1, struct.pack(">H", proto) + data)
            return
        code, ident, length = struct.unpack(">BBH", data[:4])
        body = data[4:length]
        if code == 1:                           # Configure-Request
            opts, rej, nak = [], b"", b""
            while len(body) >= 2:
                t, l = body[0], body[1]
                opts.append((t, body[:l]))
                body = body[l:]
            for t, o in opts:
                if proto == 0xc021 and t in (7, 8):
                    rej += o    # protocol and address field compression
                elif proto == 0x8021 and t != 3:
                    rej += o    # header compression, name servers
                elif proto == 0x8021 and o[2:] == b"\0\0\0\0":
                    nak += b"\x03\x06" + ip(PPP_US)
            if rej:
                self.cp_send(proto, 4, ident, rej)
            elif nak:
                self.cp_send(proto, 3, ident, nak)
            else:
                self.cp_send(proto, 2, ident, b"".join(o for _, o in opts))
            self.ppp_request(proto)
        elif code == 2:                         # Configure-Ack
            if proto == 0x8021:
                self.ppp_up = True
        elif code == 5:                         # Terminate-Request
            self.cp_send(proto, 6, ident)
        elif code == 9 and proto == 0xc021:     # Echo-Request
            self.cp_send(proto, 10, ident, b"\0\0\0\0")


class Machine:
    def __init__(self, image, simargs=()):
        """simargs: more options for the emulator (ethtest.py)."""
        self.extra = {}         # file descriptor -> what to call when
                                # it can be read
        self.simout = b""       # what the emulator itself printed
        self.ticks = []         # called every time round the loop
        self.p = subprocess.Popen(
            [SIM, "-pty", "-log", "none", *simargs, image],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL)
        # Open every serial port as soon as the emulator announces it
        out = b""
        fds = {}
        t0 = time.time()
        while time.time() - t0 < 3:
            r, _, _ = select.select([self.p.stdout], [], [], 0.2)
            if r:
                out += os.read(self.p.stdout.fileno(), 4096)
            for name, path in re.findall(
                    rb"(DUART[234]? Channel [AB]) PTY: (/dev/pts/\d+)", out):
                if name not in fds:
                    fds[name] = os.open(path.decode(),
                                        os.O_RDWR | os.O_NOCTTY)
                    tty.setraw(fds[name], termios.TCSANOW)
        if b"DUART Channel A" not in fds or b"DUART Channel B" not in fds:
            self.p.kill()
            sys.exit("no PTYs from the emulator:\n"
                     + out.decode(errors="replace"))
        self.cons = fds[b"DUART Channel A"]
        # The line under test: channel A of the last serial card (the
        # emulator's -duart2, -duart3, -duart4; units go by rising
        # address, which is that order unless -slot moves a card), or
        # the first card's channel B when there is no other card.
        self.fds = fds
        cards = [c for c in (b"DUART", b"DUART2", b"DUART3", b"DUART4")
                 if c + b" Channel A" in fds]
        if len(cards) > 1:
            self.line = "ttyd%d" % (2 * (len(cards) - 1))
            self.peer = Peer(fds[cards[-1] + b" Channel A"])
        else:
            self.line = "ttyd1"
            self.peer = Peer(fds[b"DUART Channel B"])
        self.buf = b""
        self.seq = 0

    def pump(self, wait):
        r, _, _ = select.select(
            [self.cons, self.peer.fd, self.p.stdout, *self.extra], [], [],
            wait)
        for fd in self.extra:
            if fd in r:
                self.extra[fd]()
        for tick in self.ticks:
            tick()
        if self.cons in r:
            c = os.read(self.cons, 4096)
            self.buf += c
            if VERBOSE:
                sys.stderr.write(c.decode(errors="replace"))
        if self.peer.fd in r:
            self.peer.feed(os.read(self.peer.fd, 4096))
        if self.p.stdout in r:
            self.simout = (self.simout +
                           os.read(self.p.stdout.fileno(), 65536))[-65536:]

    def expect(self, pattern, secs):
        rx = re.compile(pattern)
        t0 = time.time()
        while True:
            m = rx.search(self.buf)
            if m:
                self.buf = self.buf[m.end():]
                return m
            if time.time() - t0 > secs or self.p.poll() is not None:
                return None
            self.pump(0.2)

    def send(self, text):
        time.sleep(0.3)
        os.write(self.cons, text.encode())

    def run(self, cmd, secs=120):
        """Run a shell command: (exit status, output), status None if
        it did not come back."""
        self.seq += 1
        self.buf = b""
        sep = " " if cmd.rstrip().endswith("&") else ";"
        self.send('%s%s echo "@@"%d"@@"$?\r' % (cmd, sep, self.seq))
        m = self.expect(("@@%d@@" % self.seq + r"(\d+)").encode(), secs)
        if not m:
            return None, self.buf.decode(errors="replace")
        out = m.string[:m.start()].decode(errors="replace")
        return int(m.group(1)), out.split('@@"$?', 1)[-1]

    def wait(self, cond, secs):
        t0 = time.time()
        while not cond():
            if time.time() - t0 > secs:
                return False
            self.pump(0.2)
        return True

    def login(self):
        if not self.expect(rb"login: ", 400):
            return False
        self.send("root\r")
        if not self.expect(rb"assword:", 60):
            return False
        self.send("root\r")
        return self.expect(rb"# ", 120) is not None


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    m = Machine(sys.argv[1], os.environ.get("SIMARGS", "").split())
    peer = m.peer
    dev = "/dev/" + m.line
    results = []

    def step(name, ok, note=""):
        results.append(ok)
        print("%-9s %s  %s" % (name, "ok  " if ok else "FAIL", note))
        sys.stdout.flush()

    try:
        if not m.login():
            sys.exit("no login prompt")
        m.run("stty -echo")
        print("line: %s" % m.line)
        if m.line == "ttyd1":
            # the getty there would read what the peer sends
            m.run("kill -STOP $(ps -ax | grep '[g]etty std' | "
                  "sed 's/^ *//' | cut -d' ' -f1)")

        # the boot gives lo0 its address in the background
        st, out = m.run("until ifconfig lo0 | grep -q 127.0.0.1; do "
                        "sleep 1; done; ping -c 2 127.0.0.1", 120)
        step("loopback", st == 0 and "2 packets received" in out)

        peer.become("modem")
        st, out = m.run("chat -t 20 '' ATZ OK ATDT5551234 CONNECT "
                        "<%s >%s" % (dev, dev), 90)
        step("modem", st == 0 and peer.at_seen == ["ATZ", "ATDT5551234"],
             "modem saw %s" % " ".join(peer.at_seen))

        # tip: an AT command typed at the terminal, the modem's answer
        # on the screen, then "~." to leave
        peer.become("modem")
        m.buf = b""
        m.send("tip %s\r" % dev.replace("/dev/ttyd", "d"))
        ok = m.expect(rb"connected", 60) is not None
        m.send("ATI\r")
        ok = ok and m.expect(rb"OK", 30) is not None
        m.send("\r~.")
        ok = ok and m.expect(rb"# ", 30) is not None
        step("tip", ok and peer.at_seen == ["ATI"])

        peer.become("modem", "ppp")
        m.run("echo \"'' ATZ OK ATDT5551234 CONNECT\" > /tmp/dial")
        m.run("pppd %s 38400 %s:%s noauth nodetach "
              "connect 'chat -t 20 -f /tmp/dial' >/tmp/ppp.log 2>&1 &"
              % (dev, PPP_US, PPP_PEER), 60)
        up = m.wait(lambda: peer.ppp_up, 120)
        st, out = m.run("until ifconfig ppp0 2>/dev/null | grep -q %s; do "
                        "sleep 1; done; ping -c 3 %s"
                        % (PPP_PEER, PPP_PEER), 120) if up else (1, "")
        rtt = re.search(r"min/avg/max/stddev = [\d.]+/([\d.]+)", out)
        ok = up and st == 0 and "3 packets received" in out \
            and peer.pings == 3
        step("ppp", ok, "round trip %s ms" % (rtt.group(1) if rtt else "?"))
        if not ok:
            print(m.run("cat /tmp/ppp.log")[1])
        m.run("kill $(cat /var/run/ppp0.pid); sleep 3", 60)

        # SLIP last: slattach leaves the line in the SLIP discipline, and
        # on ttyd1 the stopped getty keeps the line open.
        peer.become("slip")
        m.run("ifconfig sl0 create; slattach -n -l -s 38400 %s & SL=$!; "
              "sleep 2; ifconfig sl0 %s %s up"
              % (dev, SLIP_US, SLIP_PEER), 60)
        st, out = m.run("ping -c 3 %s" % SLIP_PEER, 60)
        rtt = re.search(r"min/avg/max/stddev = [\d.]+/([\d.]+)", out)
        step("slip", st == 0 and "3 packets received" in out
             and peer.pings == 3,
             "round trip %s ms" % (rtt.group(1) if rtt else "?"))
        m.run("kill $SL; wait $SL; ifconfig sl0 destroy", 60)

    finally:
        m.p.kill()

    print("RESULT: %s" % ("PASS" if all(results) else "FAIL"))
    sys.exit(0 if all(results) else 1)


if __name__ == "__main__":
    main()
