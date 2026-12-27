#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Talks to Pollen's IR host link (docs/ir-host.md) over its USB serial port,
or over TLS on Wi-Fi.

  irhost.py PORT                  HELLO and CAPS
  irhost.py PORT ping [N]         N PINGs (default 100), round trip min/avg/max
  irhost.py PORT raw [SECONDS] [--baud B]
                                  claims raw mode with force and logs what the
                                  IR port hears, with Pollen's times

On Wi-Fi, instead of PORT:

  irhost.py --tcp HOST --key KEY --fingerprint HEX [ping [N] | raw ...]

HEX is the certificate's SHA-256 from Pollen's screen, Status page or
`irhost key`, colons and spaces optional. The serial port needs pyserial.
"""
import hashlib
import socket
import ssl
import struct
import sys
import time

PORT_TCP = 14239

MAGIC = 0xB7
NAMES = {0x86: "KEY_OK", 0x81: "CAPS", 0x82: "CLAIMED", 0x83: "REFUSED", 0x84: "RELEASED", 0x85: "PONG",
         0x90: "TX_DONE", 0x91: "RX_SET", 0x92: "RX", 0xFE: "ERR"}


class Link:
    def __init__(self, port):
        import serial
        self.s = serial.Serial(port, 115200, timeout=0.05)
        self.s.dtr = True
        self.buf = b""

    def write(self, data):
        self.s.write(data)

    def recv(self):
        # Whatever has arrived, or wait up to the timeout for the first byte.
        return self.s.read(max(1, self.s.in_waiting))

    def send(self, mtype, payload=b""):
        self.write(struct.pack("<BBH", MAGIC, mtype, len(payload)) + payload)

    def read(self, timeout=1.0):
        """The next message as (type, payload), or None after timeout."""
        end = time.monotonic() + timeout
        while True:
            while self.buf and self.buf[0] != MAGIC:
                self.buf = self.buf[1:]
            if len(self.buf) >= 4:
                n = struct.unpack_from("<H", self.buf, 2)[0]
                if len(self.buf) >= 4 + n:
                    m = (self.buf[1], self.buf[4:4 + n])
                    self.buf = self.buf[4 + n:]
                    return m
            if time.monotonic() > end:
                return None
            self.buf += self.recv()

    def wait(self, want, timeout=2.0):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            m = self.read(end - time.monotonic())
            if m is None:
                break
            if m[0] == want:
                return m[1]
            show(m)
        sys.exit("no %s from Pollen" % NAMES.get(want, hex(want)))


class TcpLink(Link):
    """TLS to Pollen on Wi-Fi: checks the certificate's fingerprint, then KEY."""

    def __init__(self, host, key, fingerprint):
        want = fingerprint.replace(":", "").replace(" ", "").lower()
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        raw_sock = socket.create_connection((host, PORT_TCP), timeout=10)
        self.s = ctx.wrap_socket(raw_sock)
        got = hashlib.sha256(self.s.getpeercert(binary_form=True)).hexdigest()
        if got != want:
            self.s.close()
            sys.exit("wrong certificate, SHA-256 %s" % got)
        print("%s, %s, certificate checked" % (self.s.version(), self.s.cipher()[0]))
        self.s.settimeout(0.05)
        self.buf = b""
        k = key.encode("utf-8")
        self.send(0x05, bytes([len(k)]) + k)
        self.wait(0x86)

    def write(self, data):
        self.s.sendall(data)

    def recv(self):
        try:
            d = self.s.recv(4096)
        except (socket.timeout, ssl.SSLWantReadError):
            return b""
        if not d:
            sys.exit("Pollen closed the connection")
        return d


def text(p):
    return p[1:1 + p[0]].decode("utf-8", "replace")


def show(m):
    t, p = m
    name = NAMES.get(t, "type %02X" % t)
    if t == 0xFE:
        print("ERR %d about %02X: %s" % (p[0], p[1], text(p[2:])))
    elif t == 0x83:
        print("REFUSED, holder %d: %s" % (p[1], text(p[2:])))
    elif t == 0x84:
        print("RELEASED, reason %d" % p[0])
    elif t == 0x90:
        seq, at, status = struct.unpack_from("<IQB", p)
        print("TX_DONE seq %d at %d us, status %d" % (seq, at, status))
    elif t == 0x91:
        baud, at = struct.unpack_from("<IQ", p)
        print("RX_SET %d at %d us" % (baud, at))
    else:
        print(name, p.hex(" "))


def hello(link):
    link.send(0x01, struct.pack("<H", 1))
    p = link.wait(0x81)
    version, bauds, txq, guard, modes = struct.unpack_from("<HBHHB", p)
    print("CAPS: version %d, bauds %02X, tx_queue %d, echo_guard_us %d, modes %02X, firmware %s"
          % (version, bauds, txq, guard, modes, text(p[8:])))


def ping(link, n):
    times = []
    for i in range(n):
        t0 = time.perf_counter()
        link.send(0x04, struct.pack("<I", i))
        while struct.unpack_from("<I", link.wait(0x85))[0] != i:
            pass
        times.append((time.perf_counter() - t0) * 1000)
    print("%d pings: min %.2f ms, avg %.2f ms, max %.2f ms"
          % (n, min(times), sum(times) / n, max(times)))


def raw(link, seconds, baud):
    link.send(0x02, bytes([1, 1]))
    p = link.wait(0x82)
    print("raw mode claimed, 9600 to start")
    if baud != 9600:
        link.send(0x11, struct.pack("<I", baud))
        show((0x91, link.wait(0x91)))
    end = time.monotonic() + seconds
    last_ping = time.monotonic()
    burst = b""
    try:
        while time.monotonic() < end:
            if time.monotonic() - last_ping > 10:
                link.send(0x04, struct.pack("<I", 0))
                last_ping = time.monotonic()
            m = link.read(0.5)
            if m is None or m[0] == 0x85:
                continue
            if m[0] != 0x92:
                show(m)
                continue
            rbaud, flags, start, stop, errs = struct.unpack_from("<IBQQB", m[1])
            data = m[1][22:]
            if not burst:
                burst_start = start
            burst += data
            if not flags & 1:
                err = ",".join(n for b, n in ((1, "framing"), (2, "overflow"), (4, "echo"))
                               if errs & b)
                print("%12d-%d us %6d: %d bytes%s: %s" % (
                    burst_start, stop, rbaud, len(burst), " (" + err + ")" if err else "",
                    burst.hex(" ")))
                burst = b""
    except KeyboardInterrupt:
        pass
    link.send(0x03)
    show((0x84, link.wait(0x84)))


def main():
    args = sys.argv[1:]
    if not args:
        sys.exit(__doc__)
    opts = {}
    for name in ("--baud", "--tcp", "--key", "--fingerprint"):
        if name in args:
            i = args.index(name)
            if i + 1 >= len(args):
                sys.exit(__doc__)
            opts[name] = args[i + 1]
            del args[i:i + 2]
    baud = int(opts.get("--baud", 9600))
    if "--tcp" in opts:
        if "--key" not in opts or "--fingerprint" not in opts:
            sys.exit(__doc__)
        link = TcpLink(opts["--tcp"], opts["--key"], opts["--fingerprint"])
        args.insert(0, opts["--tcp"])
    elif args:
        link = Link(args[0])
    else:
        sys.exit(__doc__)
    hello(link)
    cmd = args[1] if len(args) > 1 else ""
    if cmd == "ping":
        ping(link, int(args[2]) if len(args) > 2 else 100)
    elif cmd == "raw":
        raw(link, float(args[2]) if len(args) > 2 else 60, baud)
    elif cmd:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
