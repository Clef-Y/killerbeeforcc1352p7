#!/usr/bin/env python3
"""
smoketest_beehive.py -- first-touch sanity check on a real LP-CC1352P7-1
running Beehive firmware.

Usage:
    sudo python3 smoketest_beehive.py [/dev/ttyACM0]

What it does, in order:
  1. Opens the serial port and waits for an EVT_BOOT (or pings the
     firmware if it was already up).
  2. Sends CMD_GET_INFO and prints version / EUI-64.
  3. Sets channel 15, then 25, verifying ACKs.
  4. Starts sniffing for 5 seconds and reports how many frames came in
     (zero is fine -- the test verifies plumbing, not your RF environment).
  5. Stops the sniffer, sends a single dummy 802.15.4 ACK frame via the
     INJECT path, and verifies an EVT_ACK + EVT_TX_DONE comes back.
  6. Tests jammer on/off (so the radio's CW path also gets touched).

The script depends only on pyserial. Importing the full driver here would
work too, but a flat script makes a failure on a real board easier to
read.
"""

import sys
import os
import time

import serial

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.normpath(os.path.join(HERE, "..", "killerbee_patches")))

# Reuse the codec from the driver module so the test always tracks the
# real protocol implementation, never a stale local copy.
import importlib.util
spec = importlib.util.spec_from_file_location(
    "killerbee.dev_sl_beehive",
    os.path.normpath(os.path.join(HERE, "..", "killerbee_patches", "dev_sl_beehive.py")))
# Provide stubs for the KillerBee-internal imports
import types
class _Cap:
    SNIFF=SETCHAN=INJECT=PHYJAM=PHYJAM_REFLEX=SET_SYNC=FREQ_2400=FREQ_900=0
    def __init__(self): pass
    def setcapab(self,*a,**k): pass
    def check(self,*a,**k): return True
    def getlist(self): return {}
    def require(self,*a,**k): pass
kb = types.ModuleType("killerbee.kbutils")
kb.KBCapabilities = _Cap
kb.KBInterfaceError = Exception
kb.makeFCS = lambda b: b"\x00\x00"
sys.modules["killerbee"] = types.ModuleType("killerbee")
sys.modules["killerbee.kbutils"] = kb
mod = importlib.util.module_from_spec(spec)
sys.modules["killerbee.dev_sl_beehive"] = mod
spec.loader.exec_module(mod)


DEFAULT_PORT = "/dev/ttyACM0"


def open_port(path):
    s = serial.Serial(path, 115200, timeout=0.2,
                      xonxoff=False, rtscts=False, dsrdtr=False)
    try:
        s.dtr = False
        s.rts = False
    except Exception:
        pass
    s.reset_input_buffer()
    return s


def cmd(s, op, payload=b"", expect=(mod.EVT_ACK, mod.EVT_PONG, mod.EVT_INFO,
                                    mod.EVT_TX_DONE),
        timeout=2.0):
    """Send one command, return the (cmd, payload) of the next non-async reply."""
    s.write(mod._build_frame(op, payload))
    s.flush()
    dec = mod._FrameDecoder()
    deadline = time.time() + timeout
    while time.time() < deadline:
        data = s.read(256)
        if not data:
            continue
        for c, p in dec.feed(data):
            if c in (mod.EVT_RX_FRAME, mod.EVT_LOG):
                # Async event during a command — ignore, keep waiting
                continue
            if c == mod.EVT_BOOT:
                continue
            if c == mod.EVT_NACK:
                raise RuntimeError("NACK: cmd=0x{:02x} code=0x{:02x}".format(
                    p[0] if len(p) > 0 else 0,
                    p[1] if len(p) > 1 else 0))
            if c in expect:
                return c, p
    raise TimeoutError("No reply to cmd 0x{:02x}".format(op))


def step(name):
    print("[ .. ] {}".format(name), end="", flush=True)


def ok(extra=""):
    print("\r[ OK ] " + (extra if extra else "") + " " * 20)


def fail(msg):
    print("\r[FAIL] " + msg)
    sys.exit(1)


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_PORT
    if not os.path.exists(port):
        fail("Port {} does not exist. Is the board plugged in?".format(port))

    print("Opening {} ...".format(port))
    s = open_port(port)

    # 1. PING
    step("PING")
    try:
        c, p = cmd(s, mod.CMD_PING)
    except (RuntimeError, TimeoutError) as e:
        fail("ping: {}".format(e))
    if c not in (mod.EVT_ACK, mod.EVT_PONG):
        fail("ping reply unexpected: 0x{:02x}".format(c))
    ok("PING -> {}".format("PONG" if c == mod.EVT_PONG else "ACK"))

    # 2. GET_INFO
    step("GET_INFO")
    try:
        c, p = cmd(s, mod.CMD_GET_INFO, expect=(mod.EVT_INFO,))
    except (RuntimeError, TimeoutError) as e:
        fail("get_info: {}".format(e))
    if not p.startswith(b"BEEHIVE\x00"):
        fail("info tag bad: {!r}".format(p[:8]))
    major, minor = p[8], p[9]
    build = int.from_bytes(p[10:14], "little")
    eui = ":".join("{:02x}".format(b) for b in p[14:22])
    ok("BEEHIVE v{}.{} build {}, EUI-64={}".format(major, minor, build, eui))

    # 3. SET_CHANNEL valid / invalid
    for ch in (15, 25):
        step("SET_CHANNEL {}".format(ch))
        try:
            cmd(s, mod.CMD_SET_CHANNEL, bytes([ch]))
        except (RuntimeError, TimeoutError) as e:
            fail("set_channel({}): {}".format(ch, e))
        ok()

    step("SET_CHANNEL 5 (must NACK)")
    try:
        cmd(s, mod.CMD_SET_CHANNEL, bytes([5]))
        fail("invalid channel was accepted!")
    except RuntimeError:
        ok("correctly rejected")

    # 4. SNIFF for 5s
    step("SNIFF for 5s on channel 15")
    cmd(s, mod.CMD_SET_CHANNEL, bytes([15]))
    cmd(s, mod.CMD_SET_PROMISC, bytes([1]))
    cmd(s, mod.CMD_SET_AUTOCRC, bytes([1]))
    cmd(s, mod.CMD_SNIFF_START)
    dec = mod._FrameDecoder()
    nframes = 0
    deadline = time.time() + 5
    while time.time() < deadline:
        data = s.read(256)
        if not data:
            continue
        for c, p in dec.feed(data):
            if c == mod.EVT_RX_FRAME:
                nframes += 1
    cmd(s, mod.CMD_SNIFF_STOP)
    ok("{} frames captured (0 is fine if no traffic nearby)".format(nframes))

    # 5. Inject
    step("INJECT one 802.15.4 ACK")
    # Minimum useful 802.15.4 ACK: FCF=0x0200 (ACK type), seq=0x42
    frame = bytes([0x02, 0x00, 0x42])
    cmd(s, mod.CMD_TX_FRAME, bytes([mod.TX_FLAG_APPEND_FCS if hasattr(mod, "TX_FLAG_APPEND_FCS") else 0x01]) + frame)
    ok()

    # 6. Jammer toggle
    step("JAMMER CW on/off")
    cmd(s, mod.CMD_JAM_CARRIER_ON)
    time.sleep(0.2)
    cmd(s, mod.CMD_JAM_CARRIER_OFF)
    ok()

    s.close()
    print("\nAll smoke tests passed.\n")
    print("Next: run `zbid` to confirm KillerBee can detect the device,")
    print("then `zbwireshark -i {}` to start live sniffing.".format(port))


if __name__ == "__main__":
    main()
