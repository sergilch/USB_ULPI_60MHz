"""afebench.transport - byte transports to one board (SOFTWARE_PLAN.md 4.1)

Every transport offers the same small interface:

    t.write(data)                 send bytes (a whole frame or batch per call)
    t.read(n, timeout)            up to n bytes; fewer if the timeout expires
    t.flush_input()               drop received bytes not read yet
    t.clock.now() / .sleep(dt)    real time, or virtual time for the emulator
    t.close()

SerialTransport    COM port / tty through pyserial (CH340, FTDI, ...)
EmulatorTransport  in-process board emulator on a virtual clock: line time,
                   sleeps and gate times cost no real time, tests are deterministic
TcpTransport       raw byte stream over TCP (the emulator server, a remote bench)
RecordingTransport wraps another one and records a transcript (golden data)
ReplayTransport    plays a transcript back and checks that the writes match
"""
import collections
import json
import socket
import time


def byte_time(baud):
    return 10.0 / baud                      # 8N1: start + 8 data + stop


class RealClock:
    virtual = False

    def now(self):
        return time.monotonic()

    def sleep(self, dt):
        if dt > 0:
            time.sleep(dt)


class VirtualClock:
    virtual = True

    def __init__(self, t0=0.0):
        self.t = t0

    def now(self):
        return self.t

    def sleep(self, dt):
        if dt > 0:
            self.t += dt

    def advance_to(self, t):
        if t > self.t:
            self.t = t


class TransportError(IOError):
    pass


class Transport:
    name = "?"
    baud = 921600

    def write(self, data):
        raise NotImplementedError

    def read(self, n, timeout):
        raise NotImplementedError

    def flush_input(self):
        pass

    def close(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


# ---------------------------------------------------------------- serial port
class SerialTransport(Transport):
    def __init__(self, port, baud=921600):
        import serial                       # pyserial
        self.name = port
        self.baud = baud
        self.clock = RealClock()
        try:
            self.s = serial.Serial(port, baud, bytesize=8, parity="N", stopbits=1,
                                   timeout=0.1, write_timeout=1.0, rtscts=False, xonxoff=False)
        except serial.SerialException as e:
            raise TransportError(str(e)) from e
        self.s.reset_input_buffer()

    def write(self, data):
        try:
            self.s.write(bytes(data))
            self.s.flush()
        except Exception as e:              # unplugged adapter, ...
            raise TransportError("%s: write failed: %s" % (self.name, e)) from e

    def read(self, n, timeout):
        if n <= 0:
            return b""
        try:
            self.s.timeout = max(0.0, timeout)
            return self.s.read(n)
        except Exception as e:
            raise TransportError("%s: read failed: %s" % (self.name, e)) from e

    def flush_input(self):
        self.s.reset_input_buffer()

    def close(self):
        self.s.close()


# ---------------------------------------------------------------- emulator
class EmulatorTransport(Transport):
    """Bytes go to an emulated board (afebench.emulator.AioBoard) at line speed on
    a virtual clock.  The board answers with time-stamped bytes; read() returns
    those that have arrived by the deadline and advances the clock to the last one
    (or to the deadline).  A USB latency per read can be added (CH340-like)."""

    def __init__(self, board, baud=921600, usb_latency=0.0, clock=None):
        self.board = board
        self.baud = baud
        self.name = "emulator:%s" % getattr(board, "name", "board")
        self.clock = clock or VirtualClock()
        self.usb_latency = usb_latency
        self.rxq = collections.deque()      # (t_arrival, byte) from the board
        self.connected = True
        if getattr(board, "clock", None) is None:
            board.clock = self.clock        # board-side actions (switches) use the same time

    def write(self, data):
        if not self.connected:
            raise TransportError("%s: adapter unplugged" % self.name)
        bt = byte_time(self.baud)
        t = self.clock.now()
        for b in bytes(data):
            t += bt                          # the byte has fully arrived at the FPGA
            for item in self.board.rx_byte(b, t):
                self.rxq.append(item)
        self.clock.advance_to(t)

    def read(self, n, timeout):
        if not self.connected:
            raise TransportError("%s: adapter unplugged" % self.name)
        deadline = self.clock.now() + timeout
        for item in self.board.take_output():
            self.rxq.append(item)
        out = bytearray()
        last = None
        while self.rxq and len(out) < n and self.rxq[0][0] + self.usb_latency <= deadline:
            t, b = self.rxq.popleft()
            out.append(b)
            last = t + self.usb_latency
        if len(out) < n:
            self.clock.advance_to(deadline)
        elif last is not None:
            self.clock.advance_to(last)
        self.board.advance(self.clock.now())
        return bytes(out)

    def flush_input(self):
        self.board.advance(self.clock.now())
        self.board.take_output()
        self.rxq.clear()


# ---------------------------------------------------------------- TCP
class TcpTransport(Transport):
    def __init__(self, host, port, baud=921600):
        self.name = "tcp:%s:%d" % (host, port)
        self.baud = baud
        self.clock = RealClock()
        self.sock = socket.create_connection((host, port), timeout=5.0)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def write(self, data):
        try:
            self.sock.sendall(bytes(data))
        except OSError as e:
            raise TransportError("%s: %s" % (self.name, e)) from e

    def read(self, n, timeout):
        out = bytearray()
        end = time.monotonic() + timeout
        while len(out) < n:
            left = end - time.monotonic()
            if left <= 0:
                break
            self.sock.settimeout(left)
            try:
                chunk = self.sock.recv(n - len(out))
            except socket.timeout:
                break
            except OSError as e:
                raise TransportError("%s: %s" % (self.name, e)) from e
            if not chunk:
                raise TransportError("%s: connection closed" % self.name)
            out += chunk
        return bytes(out)

    def flush_input(self):
        self.sock.settimeout(0.0)
        try:
            while self.sock.recv(4096):
                pass
        except (BlockingIOError, socket.timeout, OSError):
            pass

    def close(self):
        self.sock.close()


# ---------------------------------------------------------------- record / replay
class RecordingTransport(Transport):
    """Pass-through that records every write / read / flush / sleep as a transcript.

    Transcript version 2 (shared with the C++ core, shared/golden/):
        ["w", hex, t]  ["r", n, hex, t]  ["f", t]  ["s", dt]  ["o", kind, answer]
    t = the clock after the event, so a replay follows the recorded time (polling
    loops that end on a timeout take the same number of turns); "o" = an operator
    answer (confirm, reading), for replaying a session with manual steps."""

    def __init__(self, inner):
        self.inner = inner
        self.name = "rec:" + inner.name
        self.baud = inner.baud
        self.clock = _RecordingClock(inner.clock, self)
        self.events = []

    def write(self, data):
        ev = ["w", bytes(data).hex()]
        self.events.append(ev)
        self.inner.write(data)
        ev.append(self.inner.clock.now())

    def read(self, n, timeout):
        got = self.inner.read(n, timeout)
        self.events.append(["r", n, got.hex(), self.inner.clock.now()])
        return got

    def flush_input(self):
        self.inner.flush_input()
        self.events.append(["f", self.inner.clock.now()])

    def note(self, kind, answer):
        """an operator answer, replayed by ReplayOperator"""
        self.events.append(["o", kind, answer])

    def close(self):
        self.inner.close()

    def save(self, path, meta=None):
        with open(path, "w") as f:
            json.dump(self.transcript(meta), f, indent=0)

    def transcript(self, meta=None):
        return {"version": 2, "meta": meta or {}, "baud": self.baud, "events": self.events}


class _RecordingClock:
    def __init__(self, inner, rec):
        self.inner, self.rec = inner, rec
        self.virtual = inner.virtual

    def now(self):
        return self.inner.now()

    def sleep(self, dt):
        self.rec.events.append(["s", dt])
        self.inner.sleep(dt)


class ReplayMismatch(AssertionError):
    pass


class ReplayTransport(Transport):
    """Plays a recorded transcript: each write must equal the recorded one, each read
    returns the recorded bytes.  Sleeps are free (virtual clock); version 2 events
    carry the recorded time, which the clock follows.  Operator answers ("o") are
    kept in self.answers for ReplayOperator."""

    def __init__(self, transcript, clock=None):
        """clock: shared by the two boards of a bench replay (one virtual time)"""
        if isinstance(transcript, str):
            with open(transcript) as f:
                transcript = json.load(f)
        self.baud = transcript.get("baud", 921600)
        self.events = [e for e in transcript["events"] if e[0] not in ("s", "o")]
        self.answers = [e for e in transcript["events"] if e[0] == "o"]
        self.pos = 0
        self.name = "replay"
        self.clock = clock or VirtualClock()

    def _next(self, kind):
        if self.pos >= len(self.events):
            raise ReplayMismatch("transcript ended, %s expected" % kind)
        e = self.events[self.pos]
        if e[0] != kind:
            raise ReplayMismatch("event %d: %s in the transcript, %s now" % (self.pos, e[0], kind))
        self.pos += 1
        return e

    def _sync(self, e, i):
        if len(e) > i:
            self.clock.advance_to(e[i])

    def write(self, data):
        e = self._next("w")
        if e[1] != bytes(data).hex():
            raise ReplayMismatch("event %d: wrote %s, transcript has %s" % (self.pos - 1, bytes(data).hex(), e[1]))
        self._sync(e, 2)

    def read(self, n, timeout):
        e = self._next("r")
        if e[1] != n:
            raise ReplayMismatch("event %d: read %d bytes, transcript read %d" % (self.pos - 1, n, e[1]))
        self._sync(e, 3)
        return bytes.fromhex(e[2])

    def flush_input(self):
        self._sync(self._next("f"), 1)

    @property
    def done(self):
        return self.pos == len(self.events)
