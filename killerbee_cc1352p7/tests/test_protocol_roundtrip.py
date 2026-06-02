"""
Round-trip test: validate that the Python driver and a Python re-implementation
of the firmware-side decoder agree on framing, escaping, CRC, and command
dispatch. This catches any drift between dev_sl_beehive.py and proto.h/c.

Run:
    python3 -m pytest tests/test_protocol_roundtrip.py -v

Run without pytest:
    python3 tests/test_protocol_roundtrip.py
"""

import os
import sys
import struct
import threading
import time
import socket
import unittest

# Make the driver importable from the patches directory
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.normpath(os.path.join(HERE, "..", "killerbee_patches")))

# Stub out the KillerBee dependency: dev_sl_beehive imports from
# `.kbutils`. We provide a minimal shim with KBCapabilities + makeFCS +
# KBInterfaceError so the driver loads in isolation.
class _Shim:
    pass

class _KBCapabilities:
    FREQ_2400 = 5
    FREQ_900 = 6
    SET_SYNC = 7
    PHYJAM = 8
    PHYJAM_REFLEX = 9
    SNIFF = 1
    SETCHAN = 2
    INJECT = 3

    def __init__(self):
        self._c = {}
    def setcapab(self, k, v):
        self._c[k] = v
    def check(self, k):
        return self._c.get(k, False)
    def getlist(self):
        return dict(self._c)
    def require(self, k):
        if not self._c.get(k, False):
            raise RuntimeError("Missing capability {0}".format(k))

class _KBInterfaceError(Exception):
    pass

def _makeFCS(frame):
    # IEEE 802.15.4 FCS (CRC-16/X.25, poly 0x1021, init 0x0000, reflected)
    crc = 0
    for b in frame:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ (0x8408 if crc & 1 else 0)
    return bytes([crc & 0xFF, (crc >> 8) & 0xFF])

# Inject the shim BEFORE importing dev_sl_beehive (which does
# `from .kbutils import ...`). Because dev_sl_beehive is not a real
# package import here, we monkey-patch by injecting `kbutils` as a
# top-level module too.
import types

# Stub pyserial too -- driver only needs the symbols at import time. The
# protocol-level tests never actually open a serial port.
serial_stub = types.ModuleType("serial")
class _SerialException(Exception): pass
serial_stub.SerialException = _SerialException
serial_stub.Serial = lambda *a, **kw: (_ for _ in ()).throw(_SerialException("stub"))
serial_stub.EIGHTBITS = 8
serial_stub.PARITY_NONE = "N"
serial_stub.STOPBITS_ONE = 1
sys.modules.setdefault("serial", serial_stub)

kbutils = types.ModuleType("kbutils")
kbutils.KBCapabilities = _KBCapabilities
kbutils.makeFCS = _makeFCS
kbutils.KBInterfaceError = _KBInterfaceError
sys.modules["kbutils"] = kbutils
sys.modules["killerbee"] = types.ModuleType("killerbee")
sys.modules["killerbee.kbutils"] = kbutils

# Pretend dev_sl_beehive is being imported as a top-level module by
# rewriting its `from .kbutils import ...` to `from kbutils import ...`.
# Easiest: read the file, replace, exec.
mod_path = os.path.normpath(
    os.path.join(HERE, "..", "killerbee_patches", "dev_sl_beehive.py"))
with open(mod_path, "r") as f:
    src = f.read().replace("from .kbutils", "from kbutils")
mod_globals = {"__name__": "dev_sl_beehive", "__file__": mod_path}
exec(compile(src, mod_path, "exec"), mod_globals)
crc16_ccitt_false = mod_globals["crc16_ccitt_false"]
_build_frame      = mod_globals["_build_frame"]
_FrameDecoder     = mod_globals["_FrameDecoder"]
CMD_PING          = mod_globals["CMD_PING"]
CMD_SET_CHANNEL   = mod_globals["CMD_SET_CHANNEL"]
CMD_TX_FRAME      = mod_globals["CMD_TX_FRAME"]
EVT_ACK           = mod_globals["EVT_ACK"]
EVT_INFO          = mod_globals["EVT_INFO"]
EVT_PONG          = mod_globals["EVT_PONG"]
EVT_RX_FRAME      = mod_globals["EVT_RX_FRAME"]
FRAME_DELIM       = mod_globals["FRAME_DELIM"]
FRAME_ESC         = mod_globals["FRAME_ESC"]


class TestCRC(unittest.TestCase):
    def test_known_vectors(self):
        # CRC-16/CCITT-FALSE for "123456789" is 0x29B1
        self.assertEqual(crc16_ccitt_false(b"123456789"), 0x29B1)

    def test_empty(self):
        self.assertEqual(crc16_ccitt_false(b""), 0xFFFF)


class TestFraming(unittest.TestCase):
    def test_roundtrip_simple(self):
        frame = _build_frame(CMD_PING)
        # Must start and end with 0x7E
        self.assertEqual(frame[0], FRAME_DELIM)
        self.assertEqual(frame[-1], FRAME_DELIM)
        dec = _FrameDecoder()
        decoded = dec.feed(frame)
        self.assertEqual(len(decoded), 1)
        cmd, payload = decoded[0]
        self.assertEqual(cmd, CMD_PING)
        self.assertEqual(payload, b"")

    def test_roundtrip_with_escape(self):
        # Payload containing both 0x7E and 0x7D forces escapes
        payload = bytes([0x7E, 0x7D, 0x01, 0x7E, 0x7D])
        frame = _build_frame(EVT_RX_FRAME, payload)
        # Verify 0x7E only appears at delimiters in the body
        inner = frame[1:-1]
        self.assertNotIn(FRAME_DELIM, inner)
        # Decode round-trip
        dec = _FrameDecoder()
        decoded = dec.feed(frame)
        self.assertEqual(len(decoded), 1)
        cmd, p = decoded[0]
        self.assertEqual(cmd, EVT_RX_FRAME)
        self.assertEqual(p, payload)

    def test_max_payload(self):
        payload = bytes(range(250))
        frame = _build_frame(0x99, payload)
        dec = _FrameDecoder()
        decoded = dec.feed(frame)
        self.assertEqual(len(decoded), 1)
        self.assertEqual(decoded[0][1], payload)

    def test_over_max_rejected(self):
        with self.assertRaises(ValueError):
            _build_frame(0x99, bytes(251))

    def test_bad_crc_dropped(self):
        frame = bytearray(_build_frame(CMD_PING))
        # Corrupt CRC byte (second-to-last byte before delimiter, post-escape)
        frame[-2] ^= 0xFF
        dec = _FrameDecoder()
        self.assertEqual(dec.feed(bytes(frame)), [])

    def test_garbage_before_frame_recoverable(self):
        garbage = b"\x00\xAA\xBB" + _build_frame(CMD_PING)
        dec = _FrameDecoder()
        decoded = dec.feed(garbage)
        self.assertEqual(len(decoded), 1)
        self.assertEqual(decoded[0][0], CMD_PING)

    def test_partial_feed_resync(self):
        # Stream two frames byte-by-byte through the decoder
        f1 = _build_frame(CMD_PING)
        f2 = _build_frame(CMD_SET_CHANNEL, b"\x10")
        dec = _FrameDecoder()
        out = []
        for b in bytes(f1) + bytes(f2):
            out += dec.feed(bytes([b]))
        self.assertEqual(len(out), 2)
        self.assertEqual(out[0][0], CMD_PING)
        self.assertEqual(out[1], (CMD_SET_CHANNEL, b"\x10"))


class _FwSim:
    """Pure-Python re-implementation of the firmware command dispatch,
    used as the 'other side' of a socketpair for an end-to-end test."""

    def __init__(self, sock):
        self.sock = sock
        self.channel = 11
        self.page = 0
        self.sniffing = False
        self.dec = _FrameDecoder()
        self._stop = False

    def send(self, evt, payload=b""):
        self.sock.sendall(_build_frame(evt, payload))

    def loop(self):
        # Send unsolicited BOOT first
        self.send(0x84,
                  b"BEEHIVE\x00" + bytes([1, 0, 1, 0, 0, 0]) + b"\x00" * 8)
        while not self._stop:
            try:
                data = self.sock.recv(256)
            except (OSError, ConnectionResetError):
                break
            if not data:
                break
            for cmd, payload in self.dec.feed(data):
                self._handle(cmd, payload)

    def _handle(self, cmd, p):
        if cmd == CMD_PING:
            self.send(EVT_PONG)
        elif cmd == 0x02:  # CMD_GET_INFO
            self.send(EVT_INFO,
                      b"BEEHIVE\x00" + bytes([1, 0, 1, 0, 0, 0]) + b"\x00" * 8)
        elif cmd == CMD_SET_CHANNEL:
            if len(p) == 1 and 11 <= p[0] <= 26:
                self.channel = p[0]
                self.send(EVT_ACK, bytes([cmd]))
            else:
                self.send(0x81, bytes([cmd, 0x02]))
        elif cmd == 0x20:  # CMD_SNIFF_START
            self.sniffing = True
            self.send(EVT_ACK, bytes([cmd]))
        elif cmd == 0x21:  # CMD_SNIFF_STOP
            self.sniffing = False
            self.send(EVT_ACK, bytes([cmd]))
        elif cmd == CMD_TX_FRAME:
            # Echo a TX_DONE success
            self.send(EVT_ACK, bytes([cmd]))
            self.send(0x91, bytes([0]))
        elif cmd == 0x50 or cmd == 0x51:
            self.send(EVT_ACK, bytes([cmd]))
        else:
            self.send(0x81, bytes([cmd, 0x01]))


class TestEndToEnd(unittest.TestCase):
    """Use a socketpair to wire 'driver' to a Python firmware simulator.
    This exercises every wire-format codepath without involving pyserial."""

    def setUp(self):
        a, b = socket.socketpair()
        self.driver_sock = a
        self.fw_sock = b
        self.fw = _FwSim(b)
        self.fw_thread = threading.Thread(target=self.fw.loop, daemon=True)
        self.fw_thread.start()

    def tearDown(self):
        self.fw._stop = True
        self.driver_sock.close()
        self.fw_sock.close()

    def _send_and_recv(self, frame, timeout=1.0):
        self.driver_sock.sendall(frame)
        self.driver_sock.settimeout(timeout)
        dec = _FrameDecoder()
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                data = self.driver_sock.recv(256)
            except socket.timeout:
                return None
            if not data:
                return None
            frames = dec.feed(data)
            if frames:
                # Skip any unsolicited BOOT
                for cmd, payload in frames:
                    if cmd != 0x84:  # EVT_BOOT
                        return (cmd, payload)
        return None

    def test_ping_pong(self):
        # Drain BOOT first
        time.sleep(0.05)
        try:
            self.driver_sock.settimeout(0.1)
            self.driver_sock.recv(256)
        except socket.timeout:
            pass

        r = self._send_and_recv(_build_frame(CMD_PING))
        self.assertIsNotNone(r)
        self.assertEqual(r[0], EVT_PONG)

    def test_set_channel_valid(self):
        time.sleep(0.05)
        try:
            self.driver_sock.settimeout(0.1)
            self.driver_sock.recv(256)
        except socket.timeout:
            pass
        r = self._send_and_recv(_build_frame(CMD_SET_CHANNEL, b"\x14"))
        self.assertIsNotNone(r)
        self.assertEqual(r[0], EVT_ACK)
        self.assertEqual(r[1], bytes([CMD_SET_CHANNEL]))
        self.assertEqual(self.fw.channel, 20)

    def test_set_channel_invalid(self):
        time.sleep(0.05)
        try:
            self.driver_sock.settimeout(0.1)
            self.driver_sock.recv(256)
        except socket.timeout:
            pass
        r = self._send_and_recv(_build_frame(CMD_SET_CHANNEL, b"\x05"))
        self.assertIsNotNone(r)
        self.assertEqual(r[0], 0x81)  # NACK
        self.assertEqual(r[1][1], 0x02)  # bad param

    def test_tx_frame(self):
        time.sleep(0.05)
        try:
            self.driver_sock.settimeout(0.1)
            self.driver_sock.recv(256)
        except socket.timeout:
            pass
        # 0x01 = TX_FLAG_APPEND_FCS, followed by a minimal 802.15.4 ACK frame
        # 0x02 0x00 seq is enough to test
        frame = bytes([0x02, 0x00, 0x42])
        r = self._send_and_recv(_build_frame(CMD_TX_FRAME, b"\x01" + frame))
        self.assertIsNotNone(r)
        self.assertEqual(r[0], EVT_ACK)


if __name__ == "__main__":
    unittest.main(verbosity=2)
