#!/usr/bin/env python3
"""
cmmc68 Ethernet test (le0, the Am7990 card).  See README.md.

  ethtest.py <full mram image with the rootfs as default root>

Boots the image in the emulator with the Ethernet card on a "network"
that is this script (the emulator's -ethnet: every frame is a UDP
datagram), logs in on the console and runs:

  attach    le0 is there, with its station address and medium
  rc.net    the boot's network script configures le0, the default
            route and the host name from files (ifconfig.le0, mygate,
            myname) and skips an interface that does not exist
  arp       the machine resolves the script's address and pings it
  ping-in   the script pings the machine: small, odd and full-size
            frames, payload compared
  flood     60 pings sent at once: more frames than the receive ring
            has buffers.  Every reply that comes back must be right
            and the interface must work afterwards
  udp       a datagram to the script's echo port and back (nc -u)
  tcp-in    TCP_KB of pseudo-random data from the script to the
            machine (nc > file)
  tcp-out   the same file back to the script; the script compares it
            with what it sent
  address   another station address (ifconfig le0 link ... active):
            frames carry it and frames to the old one are ignored
  filter    frames to another station and to a multicast group that
            nobody joined do not arrive
  downup    ifconfig le0 down, up, and ping again
  dma       (with a DMA card) full-size frames were copied by the
            DMA card, and short ones by the CPU
  errors    no error counted on the interface, nothing in the kernel
            log, and the emulator saw the driver do nothing that the
            hardware would not forgive ("VIOLATION")
  nolink    a second boot with no cable: "no carrier", one "no link"
            message, a ping that fails and does not hang
  two       a third boot with two cards, each on a network of its own:
            le0 and le1 answer pings sent to both at the same time,
            and a TCP transfer runs each way on both at once; no frame
            shows up on the wrong network
  second    a fourth boot with a card at the second address only: it
            is le0

Exit status 0 means every step passed.

Environment: SIM (emulator binary), VERBOSE=1 (echo the console),
TCP_KB (size of the TCP transfers, default 256), STEPS (comma
separated list of steps to run; attach and arp always run), SIMARGS
(more options for the emulator: with "-realtime" it runs at the
machine's speed, and then the round trip times and transfer rates are
the machine's; otherwise the emulator runs many times faster than the
script answers).
"""
import os, random, re, socket, struct, sys, time

from nettest import Machine, cksum, ip

VERBOSE = os.environ.get("VERBOSE")
TCP_KB = int(os.environ.get("TCP_KB", "256"))
STEPS = os.environ.get("STEPS")
SIMARGS = os.environ.get("SIMARGS", "").split()

US, PEER = "10.68.0.2", "10.68.0.1"     # the machine, the script
US2, PEER2 = "10.69.0.2", "10.69.0.1"   # the same on the second card
PEER_MAC = bytes.fromhex("020000000001")
CARD_MAC = bytes.fromhex("02434d4d4301")
CARD2_MAC = bytes.fromhex("02434d4d4302")
NEW_MAC = bytes.fromhex("02434d4d4307")
BCAST = b"\xff" * 6
ECHO_PORT, SOURCE_PORT, SINK_PORT = 7, 9001, 9000
MSS = 1460
RTO = 3.0               # seconds of our time; the machine is slow


def mac_str(m):
    return ":".join("%02x" % b for b in m)


class Tcp:
    """One TCP connection that the machine opened to the script.
    Sequence numbers are kept as offsets: 0 is our SYN, 1..len our
    data, len+1 our FIN."""

    def __init__(self, net, key, irs, data, wnd):
        self.net, self.key = net, key
        self.rcv_nxt = (irs + 1) & 0xffffffff
        self.iss = random.randrange(1 << 32)
        self.data = data
        self.una, self.nxt, self.max = 0, 0, 0
        self.wnd = wnd
        self.got = bytearray()
        self.fin_rcvd = False
        self.rexmits = 0
        self.t_progress = time.time()
        self.t_start = time.time()
        self.t_done = None

    @property
    def done(self):
        return self.fin_rcvd and self.una == len(self.data) + 2

    def seg(self, off, flags, payload=b"", opts=b""):
        sport, dport = self.key
        hl = 20 + len(opts)
        h = struct.pack(">HHIIBBHHH", dport, sport,
                        (self.iss + off) & 0xffffffff, self.rcv_nxt,
                        hl << 2, flags, 16384, 0, 0) + opts
        pseudo = ip(self.net.peer) + ip(self.net.us) + struct.pack(">BBH", 0, 6,
                                                 len(h) + len(payload))
        c = cksum(pseudo + h + payload)
        self.net.send_ip(6, h[:16] + struct.pack(">H", c) + h[18:] + payload)

    def pump(self):
        self.send_more()
        self.max = max(self.max, self.nxt)

    def send_more(self):
        n = len(self.data)
        if self.nxt == 0:
            self.seg(0, 0x12, opts=struct.pack(">BBH", 2, 4, MSS))
            self.nxt = 1
            return
        if self.una == 0:
            return
        while self.nxt <= n:
            room = min(self.wnd, 8 * MSS) - (self.nxt - self.una)
            if room <= 0:
                return
            k = min(MSS, n - (self.nxt - 1), room)
            self.seg(self.nxt, 0x18, self.data[self.nxt - 1:self.nxt - 1 + k])
            self.nxt += k
        # our FIN: at once when we are the source, after theirs otherwise
        if self.nxt == n + 1 and (n or self.fin_rcvd):
            self.seg(n + 1, 0x11)
            self.nxt = n + 2

    def input(self, seq, ack, flags, wnd, payload):
        if flags & 0x02:                # their SYN again
            self.nxt = 0
            self.pump()
            return
        if flags & 0x10:
            off = (ack - self.iss) & 0xffffffff
            if self.una < off <= self.max:
                self.una = off
                self.t_progress = time.time()
            self.wnd = wnd
        answer = False
        if payload:
            if seq == self.rcv_nxt:
                self.got += payload
                self.rcv_nxt = (self.rcv_nxt + len(payload)) & 0xffffffff
                self.t_progress = time.time()
            answer = True
        if flags & 0x01:
            if (seq + len(payload)) & 0xffffffff == self.rcv_nxt \
                    and not self.fin_rcvd:
                self.rcv_nxt = (self.rcv_nxt + 1) & 0xffffffff
                self.fin_rcvd = True
            answer = True
        before = self.nxt
        self.pump()
        if answer and self.nxt == before:
            self.seg(self.nxt, 0x10)
        if self.done and self.t_done is None:
            self.t_done = time.time()

    def tick(self):
        if self.done or self.una == self.nxt:
            return
        if time.time() - self.t_progress > RTO:
            self.rexmits += 1
            if VERBOSE or os.environ.get("TCPDEBUG"):
                sys.stderr.write("tcp: retransmit from %d of %d (sent to %d), window %d, fin %s\n" % (self.una, len(self.data), self.max, self.wnd, self.fin_rcvd))
            self.t_progress = time.time()
            self.nxt = self.una
            self.pump()


class Net:
    """The network: one other station, which is this script."""

    def __init__(self, us=US, peer=PEER):
        self.us, self.peer = us, peer   # the machine's address, ours
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.setblocking(False)
        self.port = self.sock.getsockname()[1]
        self.card = None        # the emulator's end of the "cable"
        self.mac = None         # the machine's address, from its ARP
        self.src_macs = []      # source address of every frame, in order
        self.frames = 0
        self.short = 0          # frames under 60 bytes
        self.pings = 0          # echo requests answered
        self.replies = {}       # (id, seq) -> payload of an echo reply
        self.arp_replies = 0
        self.udp = []
        self.conns = {}
        self.finished = []      # connections that are over
        self.ip_id = 1
        self.source = b""       # what a connection to SOURCE_PORT gets

    # -- out -----------------------------------------------------------
    def send(self, frame):
        if self.card:
            self.sock.sendto(frame, self.card)

    def send_ip(self, proto, payload, dst_mac=None, dst_ip=None):
        self.ip_id += 1
        h = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 20 + len(payload),
                        self.ip_id, 0, 64, proto, 0, ip(self.peer),
                        ip(dst_ip or self.us))
        h = h[:10] + struct.pack(">H", cksum(h)) + h[12:]
        self.send((dst_mac or self.mac) + PEER_MAC + b"\x08\x00" + h + payload)

    def send_arp(self, op, tha=b"\0" * 6, dst=BCAST):
        self.send(dst + PEER_MAC + b"\x08\x06" +
                  struct.pack(">HHBBH", 1, 0x0800, 6, 4, op) +
                  PEER_MAC + ip(self.peer) + tha + ip(self.us))

    def ping(self, ident, seq, payload, dst_mac=None, dst_ip=None):
        icmp = struct.pack(">BBHHH", 8, 0, 0, ident, seq) + payload
        icmp = icmp[:2] + struct.pack(">H", cksum(icmp)) + icmp[4:]
        self.send_ip(1, icmp, dst_mac, dst_ip)

    # -- in ------------------------------------------------------------
    def readable(self):
        while True:
            try:
                frame, self.card = self.sock.recvfrom(4096)
            except BlockingIOError:
                break
            self.frame(frame)

    def tick(self):
        for key, c in list(self.conns.items()):
            c.tick()
            if c.done:
                self.finished.append(self.conns.pop(key))

    def frame(self, f):
        self.frames += 1
        if len(f) < 60:
            self.short += 1
        if len(f) < 14:
            return
        dst, src, etype = f[:6], f[6:12], f[12:14]
        self.src_macs.append(src)
        if dst != PEER_MAC and dst != BCAST:
            return
        if etype == b"\x08\x06":
            op = struct.unpack(">H", f[20:22])[0]
            if f[28:32] != ip(self.us):          # sender: the machine
                return
            if op == 1 and f[38:42] == ip(self.peer):
                self.mac = src
                self.send_arp(2, src, src)
            elif op == 2:
                self.mac = src
                self.arp_replies += 1
        elif etype == b"\x08\x00":
            self.ip_in(f[14:])

    def ip_in(self, p):
        if len(p) < 20 or p[0] != 0x45 or cksum(p[:20]) != 0:
            return
        total = struct.unpack(">H", p[2:4])[0]
        if p[16:20] != ip(self.peer) or total > len(p):
            return
        if struct.unpack(">H", p[6:8])[0] & 0x3fff:
            return                          # a fragment: not expected
        proto, d = p[9], p[20:total]
        if proto == 1 and len(d) >= 8 and cksum(d) == 0:
            if d[0] == 8:
                self.pings += 1
                r = b"\0\0\0\0" + d[4:]
                r = r[:2] + struct.pack(">H", cksum(r)) + r[4:]
                self.send_ip(1, r)
            elif d[0] == 0:
                self.replies[struct.unpack(">HH", d[4:8])] = d[8:]
        elif proto == 17 and len(d) >= 8:
            sport, dport, ulen = struct.unpack(">HHH", d[:6])
            if dport == ECHO_PORT:
                self.udp.append(d[8:ulen])
                u = struct.pack(">HHHH", dport, sport, ulen, 0) + d[8:ulen]
                self.send_ip(17, u)         # checksum 0: none
        elif proto == 6 and len(d) >= 20:
            pseudo = p[12:20] + struct.pack(">BBH", 0, 6, len(d))
            if cksum(pseudo + d) != 0:
                return
            sport, dport, seq, ack, off, flags, wnd = struct.unpack(
                ">HHIIBBH", d[:16])
            key = (sport, dport)
            payload = d[(off >> 4) * 4:]
            c = self.conns.get(key)
            if flags & 0x04:
                self.conns.pop(key, None)
                return
            if c is None:
                if flags & 0x17 != 0x02 or \
                        dport not in (SOURCE_PORT, SINK_PORT):
                    return
                c = self.conns[key] = Tcp(
                    self, key, seq,
                    self.source if dport == SOURCE_PORT else b"", wnd)
            c.input(seq, ack, flags, wnd, payload)


def boot(image, simargs):
    m = Machine(image, simargs)
    if not m.login():
        m.p.kill()
        sys.exit("no login prompt")
    m.run("stty -echo")
    return m


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    image = sys.argv[1]
    results = []
    net = Net()

    def step(name, ok, note=""):
        if ok is None:
            return
        results.append(bool(ok))
        print("%-8s %s  %s" % (name, "ok  " if ok else "FAIL", note))
        sys.stdout.flush()

    def want(name):
        return not STEPS or name in STEPS.split(",")

    def ping_in(m, sizes, dst_mac=None, dst_ip=None, secs=20, ident=0x4343,
                net=net):
        """Echo requests from the script; how many came back right."""
        rnd = random.Random(len(sizes))
        net.replies.clear()
        sent = {}
        for seq, size in enumerate(sizes):
            sent[(ident, seq)] = bytes(rnd.randrange(256)
                                       for _ in range(size))
            net.ping(ident, seq, sent[(ident, seq)], dst_mac, dst_ip)
        m.wait(lambda: len(net.replies) >= len(sent), secs)
        good = sum(net.replies.get(k) == v for k, v in sent.items())
        bad = sum(k not in sent or sent[k] != v
                  for k, v in net.replies.items())
        return good, bad

    def rate(out):
        """The machine's own seconds for a transfer, and KB/s."""
        f = re.search(r"secs=(\d+)", out)
        if not f:
            return "?"
        secs = int(f.group(1))
        return "%d s (%d KB/s)" % (secs, TCP_KB / max(secs, 1))

    def guest_ping(m, count=3, peer=PEER):
        st, out = m.run("ping -c %d -w %d %s" % (count, 10 + count, peer),
                        120)
        rtt = re.search(r"min/avg/max/stddev = [\d.]+/([\d.]+)", out)
        return ("%d packets received" % count in out,
                "round trip %s ms" % (rtt.group(1) if rtt else "?"))

    m = boot(image, ["-ethnet", str(net.port)] + SIMARGS)
    m.extra[net.sock.fileno()] = net.readable
    m.ticks.append(net.tick)
    try:
        st, out = m.run("ifconfig le0")
        step("attach", st == 0 and mac_str(CARD_MAC) in out
             and "10baseT" in out, "address %s" % mac_str(CARD_MAC))
        if st != 0:
            print(out)
            raise SystemExit

        # The boot's configuration script, with files of ours: the
        # root file system is read-only and its own ifconfig.le0
        # configures nothing.  xx9 is an interface that is not there.
        unconf = "inet " not in out
        m.run("mkdir /tmp/net; cd /tmp/net; echo cmmc-test > myname; "
              "echo %s > mygate; echo up > ifconfig.xx9; cd /" % PEER, 60)
        m.run("(echo '# test'; echo; echo inet %s/24) "
              "> /tmp/net/ifconfig.le0" % US, 60)
        st, out = m.run("NETCONF=/tmp/net sh /etc/rc.net", 120)
        st2, out2 = m.run("hostname; ifconfig le0 | grep inet; "
                          "route -n show | grep default", 60)
        step("rc.net", unconf and st == 0 and out.strip() == ""
             and "cmmc-test" in out2 and "inet %s/24" % US in out2
             and re.search(r"default\s+%s" % re.escape(PEER), out2),
             "address, default route and host name from files")
        m.run("ifconfig le0 inet %s/24" % US, 60)

        ok, note = guest_ping(m)
        st, out = m.run("ifconfig le0; arp -an")
        step("arp", ok and net.pings == 3 and net.mac == CARD_MAC
             and mac_str(PEER_MAC) in out and "status: active" in out,
             note)

        if want("ping-in"):
            net.arp_replies = 0
            net.send_arp(1)
            m.wait(lambda: net.arp_replies, 20)
            sizes = [0, 1, 17, 18, 19, 56, 100, 101, 511, 1024, 1471, 1472]
            good, bad = ping_in(m, sizes)
            step("ping-in", net.arp_replies == 1 and good == len(sizes)
                 and not bad, "%d of %d sizes, to 1472 bytes"
                 % (good, len(sizes)))

        if want("flood"):
            st, before = m.run("netstat -in -I le0 | sed -n 2p")
            good, bad = ping_in(m, [64 + i for i in range(60)], secs=30)
            st, after = m.run("netstat -in -I le0 | sed -n 2p")
            ok, note = guest_ping(m)
            ierrs = (int(after.split()[5]) - int(before.split()[5])
                     if len(after.split()) > 5 and len(before.split()) > 5
                     else -1)
            # the ring has 32 buffers; what the LANCE had no buffer
            # for is counted, the rest must come back
            step("flood", good >= 30 and not bad and ok
                 and good + ierrs >= 60 - 28,
                 "%d of 60 answered, %d input errors counted"
                 % (good, ierrs))

        if want("udp"):
            st, out = m.run("echo datagram-$$-test | nc -u -w 3 %s %d"
                            % (PEER, ECHO_PORT), 60)
            step("udp", len(net.udp) == 1 and
                 re.search(r"datagram-\d+-test", out) is not None)

        if want("tcp-in") or want("tcp-out"):
            net.source = random.Random(68).randbytes(TCP_KB * 1024)
            net.finished.clear()
            st, out = m.run("S=$(date +%%s); nc -d %s %d > /tmp/blob; "
                            "echo secs=$(($(date +%%s) - S)); "
                            "ls -l /tmp/blob" % (PEER, SOURCE_PORT), 900)
            m.wait(lambda: net.finished, 30)
            c = net.finished[0] if net.finished else None
            step("tcp-in", st == 0 and c is not None
                 and " %d " % len(net.source) in out,
                 "%d KB in %s, %d retransmissions by the script"
                 % (TCP_KB, rate(out), c.rexmits if c else -1))

            net.finished.clear()
            st, out = m.run("S=$(date +%%s); nc -N %s %d < /tmp/blob; "
                            "echo secs=$(($(date +%%s) - S))"
                            % (PEER, SINK_PORT), 900)
            m.wait(lambda: net.finished, 30)
            c = net.finished[0] if net.finished else None
            same = c is not None and bytes(c.got) == net.source
            step("tcp-out", st == 0 and same,
                 "%d KB in %s, %s"
                 % (TCP_KB, rate(out),
                    "same data" if same else "%d bytes arrived"
                    % (len(c.got) if c else 0)))
            m.run("rm -f /tmp/blob")

        if want("address"):
            st, out = m.run("ifconfig le0 link %s active; sleep 2; "
                            "ifconfig le0" % mac_str(NEW_MAC), 60)
            shown = "address: %s" % mac_str(NEW_MAC) in out
            del net.src_macs[:]
            net.mac = None
            net.send_arp(1)
            m.wait(lambda: net.mac, 20)
            now = net.mac
            good, bad = ping_in(m, [56, 600], secs=20, ident=0x4444)
            old, _ = ping_in(m, [56], dst_mac=CARD_MAC, secs=4, ident=0x4445)
            only_new = set(net.src_macs) == {NEW_MAC}
            step("address", shown and now == NEW_MAC and good == 2
                 and old == 0 and only_new,
                 "%s answers, %s does not" % (mac_str(NEW_MAC),
                                              mac_str(CARD_MAC)))
            # and back, so that the steps can run in any order
            m.run("ifconfig le0 link %s active; sleep 2"
                  % mac_str(CARD_MAC), 60)
            net.mac = None
            net.send_arp(1)
            m.wait(lambda: net.mac, 20)

        if want("filter"):
            st, before = m.run("netstat -in -I le0 | sed -n 2p")
            other, _ = ping_in(m, [56], dst_mac=bytes.fromhex("0200000000aa"),
                               secs=3, ident=0x4446)
            group, _ = ping_in(m, [56], dst_mac=bytes.fromhex("01005e010203"),
                               secs=3, ident=0x4447)
            st, after = m.run("netstat -in -I le0 | sed -n 2p")
            mine, _ = ping_in(m, [56], secs=20, ident=0x4448)
            b, a = before.split(), after.split()
            seen = int(a[4]) - int(b[4]) if len(a) > 4 and len(b) > 4 else -1
            step("filter", other == 0 and group == 0 and mine == 1
                 and seen == 0, "%d of 2 foreign frames reached the driver"
                 % seen)

        if want("downup"):
            m.run("ifconfig le0 down; sleep 1", 60)
            down, _ = ping_in(m, [56], secs=3, ident=0x4449)
            m.run("ifconfig le0 up; sleep 1", 60)
            ok, note = guest_ping(m)
            up, _ = ping_in(m, [56, 1472], secs=20, ident=0x444a)
            step("downup", down == 0 and ok and up == 2, note)

        st, out = m.run("dmesg | grep -c 'le0: frames copied by dmac0'; "
                        "vmstat -e | grep '^le0 '", 60)
        if out.split() and out.split()[0] == "1":
            f = re.search(r"copied by DMA\s+(\d+)", out)
            g = re.search(r"copied by the CPU\s+(\d+)", out)
            step("dma", f and g and int(f.group(1)) > 500
                 and int(g.group(1)) > 100,
                 "%s blocks by the DMA card, %s pieces by the CPU"
                 % (f.group(1) if f else "?", g.group(1) if g else "?"))
        else:
            print("dma      -     frames are copied by the CPU")

        if want("errors"):
            st, out = m.run("netstat -in -I le0 | sed -n 2p; "
                            "dmesg | grep -c '^le0: '", 60)
            f = out.split()
            # input errors are the frames the flood had no buffers for
            viol = m.simout.count(b"VIOLATION")
            oerrs = int(f[7]) if len(f) > 9 else -1
            msgs = int(f[-1]) if f else -1
            # three lines from the attach, with the DMA card's
            step("errors", oerrs == 0 and msgs <= 3 and viol == 0
                 and net.short == 0,
                 "%s frames in, %s out, %d output errors, %d violations, "
                 "%d short frames" % (f[4] if len(f) > 9 else "?",
                                      f[6] if len(f) > 9 else "?",
                                      oerrs, viol, net.short))
            if viol:
                print(m.simout.decode(errors="replace"))
    finally:
        m.p.kill()

    if want("nolink"):
        m = boot(image, ["-eth"])
        try:
            m.run("ifconfig le0 inet %s/24" % US, 60)
            st, out = m.run("ifconfig le0")
            t0 = time.time()
            st2, out2 = m.run("ping -c 3 -w 6 %s" % PEER, 120)
            st3, out3 = m.run("dmesg | grep '^le0: no link' | wc -l; "
                              "netstat -in -I le0 | sed -n 2p", 60)
            f = out3.split()
            step("nolink", "status: no carrier" in out and st2 is not None
                 and "0 packets received" in out2 and f and f[0] == "1"
                 and m.simout.count(b"VIOLATION") == 0,
                 "%s 'no link' message, %s output errors"
                 % (f[0] if f else "?", f[8] if len(f) > 9 else "?"))
        finally:
            m.p.kill()

    if want("two"):
        # Two cards, each on a network of its own
        net2 = Net(US2, PEER2)
        net.frames = 0
        del net.src_macs[:]
        m = boot(image, ["-ethnet", str(net.port),
                         "-ethnet2", str(net2.port)] + SIMARGS)
        for n in (net, net2):
            m.extra[n.sock.fileno()] = n.readable
            m.ticks.append(n.tick)
        try:
            st, out = m.run("ifconfig le0 | grep address; "
                            "ifconfig le1 | grep address", 60)
            found = mac_str(CARD_MAC) in out and mac_str(CARD2_MAC) in out
            m.run("ifconfig le0 inet %s/24; ifconfig le1 inet %s/24"
                  % (US, US2), 60)
            ok1, _ = guest_ping(m)
            ok2, _ = guest_ping(m, peer=PEER2)
            for n in (net, net2):
                n.arp_replies = 0
                n.send_arp(1)
            m.wait(lambda: net.arp_replies and net2.arp_replies, 20)
            # pings to both at once: the two cards interrupt together
            sizes = [56, 1472, 300, 1001] * 4
            rnd = random.Random(2)
            sent = {}
            for n in (net, net2):
                n.replies.clear()
            for seq, size in enumerate(sizes):
                sent[seq] = bytes(rnd.randrange(256) for _ in range(size))
                net.ping(0x4501, seq, sent[seq])
                net2.ping(0x4502, seq, sent[seq][::-1])
            m.wait(lambda: len(net.replies) >= len(sizes)
                   and len(net2.replies) >= len(sizes), 40)
            good1 = sum(net.replies.get((0x4501, q)) == v
                        for q, v in sent.items())
            good2 = sum(net2.replies.get((0x4502, q)) == v[::-1]
                        for q, v in sent.items())
            # a transfer on each at the same time
            net.source = random.Random(1).randbytes(96 * 1024)
            net2.source = random.Random(2).randbytes(96 * 1024)
            for n in (net, net2):
                n.finished.clear()
            st, out = m.run("nc -d %s %d > /tmp/a & nc -d %s %d > /tmp/b; "
                            "wait; ls -l /tmp/a /tmp/b"
                            % (PEER, SOURCE_PORT, PEER2, SOURCE_PORT), 900)
            both = out.count(" %d " % len(net.source)) == 2
            for n in (net, net2):
                n.finished.clear()
            st, out = m.run("nc -N %s %d < /tmp/a & nc -N %s %d < /tmp/b; "
                            "wait" % (PEER, SINK_PORT, PEER2, SINK_PORT), 900)
            m.wait(lambda: net.finished and net2.finished, 30)
            back = (bool(net.finished and net2.finished)
                    and bytes(net.finished[0].got) == net.source
                    and bytes(net2.finished[0].got) == net2.source)
            apart = (set(net.src_macs) == {CARD_MAC}
                     and set(net2.src_macs) == {CARD2_MAC})
            viol = m.simout.count(b"VIOLATION")
            step("two", found and ok1 and ok2 and good1 == len(sizes)
                 and good2 == len(sizes) and both and back and apart
                 and viol == 0,
                 "le0 and le1: %d and %d of %d pings, 96 KB each way on "
                 "both at once%s" % (good1, good2, len(sizes),
                                     "" if back else " FAILED"))
        finally:
            m.p.kill()

        # Only the card at the second address: it is le0
        net2 = Net()
        m = boot(image, ["-ethnet2", str(net2.port)] + SIMARGS)
        m.extra[net2.sock.fileno()] = net2.readable
        m.ticks.append(net2.tick)
        try:
            st, out = m.run("ifconfig le0 | grep address; ifconfig le1", 60)
            m.run("ifconfig le0 inet %s/24" % US, 60)
            ok, note = guest_ping(m)
            good, bad = ping_in(m, [56, 1472], net=net2, ident=0x4503)
            step("second", mac_str(CARD_MAC) in out and st != 0 and ok
                 and good == 2 and m.simout.count(b"VIOLATION") == 0,
                 "a card at the second address alone is le0")
        finally:
            m.p.kill()

    print("RESULT: %s" % ("PASS" if results and all(results) else "FAIL"))
    sys.exit(0 if results and all(results) else 1)


if __name__ == "__main__":
    main()
