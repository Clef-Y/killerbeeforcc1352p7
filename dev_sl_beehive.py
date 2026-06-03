'''
KillerBee driver for the TI LP-CC1352P7-1 LaunchPad running the
"Beehive" custom firmware.

(C) 2026  --  Distributed under the same BSD license as KillerBee.

This driver targets the Python 3 / master branch of killerbee. It speaks
the framed binary protocol documented in
    firmware/cc1352p7_beehive/docs/PROTOCOL.md

The device is enumerated by kbutils as a serial port (CDC-ACM exposed by the
on-board XDS110 debugger of the LaunchPad). Detection is performed in
kbutils.iscc1352p7() by sending CMD_GET_INFO and looking for "BEEHIVE\\0" in
the EVT_INFO reply.

Supported capabilities:
  - FREQ_2400        (IEEE 802.15.4 2.4 GHz O-QPSK, page 0; chans 11..26)
  - FREQ_900         (sub-GHz pages 1..4; see PAGE_CHAN_RANGE / PROTOCOL.md)
  - SNIFF
  - SETCHAN
  - INJECT
  - PHYJAM           (CW carrier jamming)
  - PHYJAM_REFLEX    (reflexive jamming - TX as soon as RX preamble detected)
  - SET_SYNC         (not supported by RF Core in std PHY; raises Capability)
'''

import os
import time
import struct
import threading
import logging
from datetime import datetime, timedelta

import serial  # pyserial

from .kbutils import KBCapabilities, makeFCS, KBInterfaceError

logger = logging.getLogger(__name__)

# ----- Wire protocol constants (match firmware/.../proto.h) -----

FRAME_DELIM = 0x7E
FRAME_ESC   = 0x7D
ESC_XOR     = 0x20

# Host -> firmware
CMD_PING            = 0x01
CMD_GET_INFO        = 0x02
CMD_RESET           = 0x03
CMD_SET_CHANNEL     = 0x10
CMD_SET_PAGE        = 0x11
CMD_SET_TXPOWER     = 0x12
CMD_SNIFF_START     = 0x20
CMD_SNIFF_STOP      = 0x21
CMD_TX_FRAME        = 0x30
CMD_JAM_CARRIER_ON  = 0x40
CMD_JAM_CARRIER_OFF = 0x41
CMD_JAM_REFLEX_ON   = 0x42
CMD_JAM_REFLEX_OFF  = 0x43
CMD_SET_PROMISC     = 0x50
CMD_SET_AUTOCRC     = 0x51

# Firmware -> host
EVT_ACK             = 0x80
EVT_NACK            = 0x81
EVT_PONG            = 0x82
EVT_INFO            = 0x83
EVT_BOOT            = 0x84
EVT_RX_FRAME        = 0x90
EVT_TX_DONE         = 0x91
EVT_LOG             = 0xF0

NACK_STRINGS = {
    0x01: "Unknown command",
    0x02: "Bad parameter",
    0x03: "Wrong state",
    0x04: "Radio busy / RF Core error",
    0x05: "Frame too long",
    0x06: "CCA failed",
    0x07: "Not supported by current page",
}

DEFAULT_BAUD = 115200
SERIAL_READ_TIMEOUT = 0.05  # seconds per read poll
COMMAND_TIMEOUT_S   = 2.0   # max time waiting for a synchronous ACK

# Page constants for the FW-level "page" byte. The driver maps the Killerbee
# `page` argument 1:1 onto these firmware pages.
PAGE_2400_OQPSK = 0   # IEEE 802.15.4 2.4 GHz O-QPSK 250 kbps,  ch 11..26
PAGE_868_GFSK   = 1   # EU 863-870 MHz 802.15.4g SUN 2-GFSK 200kbps, ch 0..33
PAGE_779_GFSK   = 2   # China 779-787 MHz band centres,          ch 0..3
PAGE_915_GFSK   = 3   # US 902-928 MHz (915 MHz channel grid),   ch 0..9
PAGE_900_LRM    = 4   # SimpleLink Long Range (SLR) 2.5 kbps,    ch 0..9

# fw page -> inclusive (min_channel, max_channel)
PAGE_CHAN_RANGE = {
    PAGE_2400_OQPSK: (11, 26),
    PAGE_868_GFSK:   (0, 33),
    PAGE_779_GFSK:   (0, 3),
    PAGE_915_GFSK:   (0, 9),
    PAGE_900_LRM:    (0, 9),
}


# ---------------------------------------------------------------------------
# CRC-16/CCITT-FALSE (poly=0x1021, init=0xFFFF, no reflect, no xorout)
# ---------------------------------------------------------------------------
def crc16_ccitt_false(buf):
    crc = 0xFFFF
    for b in buf:
        crc ^= b << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


# ---------------------------------------------------------------------------
# Wire codec
# ---------------------------------------------------------------------------
def _escape(payload_bytes):
    out = bytearray([FRAME_DELIM])
    for b in payload_bytes:
        if b == FRAME_DELIM or b == FRAME_ESC:
            out.append(FRAME_ESC)
            out.append(b ^ ESC_XOR)
        else:
            out.append(b)
    out.append(FRAME_DELIM)
    return bytes(out)


def _build_frame(cmd, payload=b""):
    if isinstance(payload, (list, tuple)):
        payload = bytes(payload)
    if isinstance(payload, str):
        payload = payload.encode("latin-1")
    if len(payload) > 250:
        raise ValueError("payload too long ({} > 250)".format(len(payload)))
    body = bytes([cmd, len(payload)]) + payload
    crc = crc16_ccitt_false(body)
    body += bytes([crc & 0xFF, (crc >> 8) & 0xFF])
    return _escape(body)


class _FrameDecoder(object):
    '''Stream-fed unescape + frame extractor. Yields (cmd, payload) tuples.'''

    def __init__(self):
        self._buf = bytearray()
        self._in_frame = False
        self._escape = False

    def feed(self, data):
        frames = []
        for b in data:
            if b == FRAME_DELIM:
                if self._in_frame and len(self._buf) >= 4:
                    f = self._decode(bytes(self._buf))
                    if f is not None:
                        frames.append(f)
                self._buf = bytearray()
                self._in_frame = True
                self._escape = False
                continue
            if not self._in_frame:
                continue
            if self._escape:
                self._buf.append(b ^ ESC_XOR)
                self._escape = False
            elif b == FRAME_ESC:
                self._escape = True
            else:
                self._buf.append(b)
        return frames

    def _decode(self, body):
        if len(body) < 4:
            return None
        cmd = body[0]
        ln = body[1]
        if len(body) != 2 + ln + 2:
            logger.debug("Beehive: dropping frame with bad length "
                         "(cmd=0x%02x len=%d total=%d)", cmd, ln, len(body))
            return None
        payload = bytes(body[2:2 + ln])
        crc_rx = body[-2] | (body[-1] << 8)
        crc_calc = crc16_ccitt_false(body[:-2])
        if crc_rx != crc_calc:
            logger.debug("Beehive: dropping frame with bad CRC "
                         "(cmd=0x%02x got=0x%04x want=0x%04x)",
                         cmd, crc_rx, crc_calc)
            return None
        return (cmd, payload)


# ---------------------------------------------------------------------------
# Driver
# ---------------------------------------------------------------------------
class SL_BEEHIVE(object):
    '''KillerBee device class for LP-CC1352P7-1 + Beehive firmware.'''

    # Class name `SL_BEEHIVE` is what __init__.py will instantiate when the
    # caller passes hardware="sl_beehive" or kbutils detects this device.

    def __init__(self, dev, baudrate=DEFAULT_BAUD):
        self._channel = None
        self._page = PAGE_2400_OQPSK
        self.dev = dev
        self.handle = None
        self._baud = baudrate

        # RX plumbing
        self._dec = _FrameDecoder()
        self._rx_lock = threading.Lock()
        self._rx_thread = None
        self._rx_running = False

        # Queues. Synchronous replies (ACK/NACK/INFO) wake the command thread,
        # async events (RX_FRAME, TX_DONE, LOG) are queued for the API user.
        self._reply_event = threading.Event()
        self._reply_payload = None    # (cmd, payload) of last reply
        self._rx_frames = []          # list of dicts (decoded RX frames)
        self._tx_done = None          # last TX_DONE status, or None

        # State
        self._stream_open = False
        self._jam_carrier = False
        self._jam_reflex = False
        self._info = None             # tuple (major, minor, build, eui64)

        self.capabilities = KBCapabilities()
        self._open_serial()
        self._set_capabilities()

    # ------------------------------------------------------------------ I/O
    def _open_serial(self):
        try:
            self.handle = serial.Serial(
                self.dev,
                baudrate=self._baud,
                bytesize=serial.EIGHTBITS,
                parity=serial.PARITY_NONE,
                stopbits=serial.STOPBITS_ONE,
                timeout=SERIAL_READ_TIMEOUT,
                xonxoff=False,
                rtscts=False,
                dsrdtr=False,
            )
        except serial.SerialException as e:
            raise KBInterfaceError(
                "Unable to open Beehive serial port {0}: {1}".format(self.dev, e))

        # Some bootloaders / USB hubs assert DTR/RTS on open and reset the
        # MCU. Drop them deliberately.
        try:
            self.handle.dtr = False
            self.handle.rts = False
        except Exception:
            pass

        # Start RX worker
        self._rx_running = True
        self._rx_thread = threading.Thread(
            target=self._rx_loop, name="beehive-rx", daemon=True)
        self._rx_thread.start()

        # Hello — handshake with PING. We tolerate the unsolicited EVT_BOOT
        # that the firmware emits after a power-on.
        deadline = time.time() + 3.0
        ok = False
        while time.time() < deadline:
            try:
                self._send_cmd(CMD_PING, expect=(EVT_ACK, EVT_PONG),
                               timeout=0.5)
                ok = True
                break
            except KBInterfaceError:
                continue
        if not ok:
            self.close()
            raise KBInterfaceError(
                "Beehive firmware did not respond to PING on {0}".format(self.dev))

        # Fetch info string for get_dev_info()
        try:
            cmd, payload = self._send_cmd(CMD_GET_INFO, expect=(EVT_INFO,),
                                          timeout=1.0)
            self._info = self._parse_info(payload)
        except KBInterfaceError as e:
            logger.warning("Beehive: GET_INFO failed: %s", e)
            self._info = (0, 0, 0, b"\x00" * 8)

    def _rx_loop(self):
        # Pyserial blocks up to `timeout` per read; keep loop responsive.
        while self._rx_running:
            try:
                data = self.handle.read(256)
            except (serial.SerialException, OSError) as e:
                logger.debug("Beehive: serial read error: %s", e)
                break
            if not data:
                continue
            try:
                frames = self._dec.feed(data)
            except Exception as e:
                logger.warning("Beehive: decoder error: %s", e)
                continue
            for cmd, payload in frames:
                self._dispatch(cmd, payload)

    def _dispatch(self, cmd, payload):
        # Async event types: queue them.
        if cmd == EVT_RX_FRAME:
            decoded = self._decode_rx_frame(payload)
            if decoded is not None:
                with self._rx_lock:
                    self._rx_frames.append(decoded)
            return
        if cmd == EVT_TX_DONE:
            self._tx_done = payload[0] if payload else 0
            return
        if cmd == EVT_LOG:
            try:
                logger.info("[FW] %s", payload.decode("utf-8", "replace").rstrip())
            except Exception:
                pass
            return
        if cmd == EVT_BOOT:
            # Treat as info; if a command is waiting it will time out and
            # be retried by the caller (we never confuse BOOT for an ACK).
            logger.info("Beehive: firmware booted")
            return
        # Anything else is a synchronous reply.
        self._reply_payload = (cmd, payload)
        self._reply_event.set()

    def _send_cmd(self, cmd, payload=b"", expect=None, timeout=COMMAND_TIMEOUT_S):
        '''Send a command and synchronously wait for a reply.

        `expect` is a tuple of acceptable reply opcodes. EVT_NACK is always
        accepted and converted into a KBInterfaceError.
        '''
        frame = _build_frame(cmd, payload)
        self._reply_event.clear()
        self._reply_payload = None
        try:
            self.handle.write(frame)
            self.handle.flush()
        except serial.SerialException as e:
            raise KBInterfaceError("Beehive: serial write failed: {0}".format(e))

        if not self._reply_event.wait(timeout):
            raise KBInterfaceError(
                "Beehive: timeout waiting for reply to cmd 0x{0:02x}".format(cmd))

        rcmd, rpayload = self._reply_payload
        if rcmd == EVT_NACK:
            err = rpayload[1] if len(rpayload) >= 2 else 0
            raise KBInterfaceError(
                "Beehive NACK for cmd 0x{0:02x}: {1}".format(
                    cmd, NACK_STRINGS.get(err, "code 0x{0:02x}".format(err))))
        if expect is not None and rcmd not in expect:
            raise KBInterfaceError(
                "Beehive: unexpected reply 0x{0:02x} to cmd 0x{1:02x}".format(
                    rcmd, cmd))
        return rcmd, rpayload

    # ------------------------------------------------------------------ Capabilities
    def _set_capabilities(self):
        self.capabilities.setcapab(KBCapabilities.FREQ_2400, True)
        self.capabilities.setcapab(KBCapabilities.FREQ_900,  True)
        self.capabilities.setcapab(KBCapabilities.SNIFF,     True)
        self.capabilities.setcapab(KBCapabilities.SETCHAN,   True)
        self.capabilities.setcapab(KBCapabilities.INJECT,    True)
        self.capabilities.setcapab(KBCapabilities.PHYJAM,    True)
        self.capabilities.setcapab(KBCapabilities.PHYJAM_REFLEX, True)
        # The RF Core's IEEE-mode preamble/SFD is not user-programmable in
        # standard 802.15.4 PHY; SET_SYNC requires raw PHY override. Mark
        # unsupported so attempts raise a clean capability error.
        self.capabilities.setcapab(KBCapabilities.SET_SYNC, False)

    def check_capability(self, capab):
        return self.capabilities.check(capab)

    def get_capabilities(self):
        return self.capabilities.getlist()

    # ------------------------------------------------------------------ Misc
    @staticmethod
    def _parse_info(payload):
        # "BEEHIVE\0" + major + minor + build(LE32) + eui64(8)
        try:
            tag, rest = payload.split(b"\x00", 1)
        except ValueError:
            return (0, 0, 0, b"\x00" * 8)
        if tag != b"BEEHIVE":
            return (0, 0, 0, b"\x00" * 8)
        if len(rest) < 1 + 1 + 4 + 8:
            return (0, 0, 0, b"\x00" * 8)
        major = rest[0]
        minor = rest[1]
        build = struct.unpack("<I", rest[2:6])[0]
        eui64 = rest[6:14]
        return (major, minor, build, eui64)

    def get_dev_info(self):
        major, minor, build, eui64 = self._info or (0, 0, 0, b"\x00" * 8)
        return [
            self.dev,
            "LP-CC1352P7-1 Beehive v{0}.{1} (build {2})".format(major, minor, build),
            ":".join("{:02x}".format(b) for b in eui64),
        ]

    def close(self):
        # Make best effort to leave the radio idle.
        try:
            if self._stream_open:
                self._send_cmd(CMD_SNIFF_STOP, expect=(EVT_ACK,), timeout=0.5)
            if self._jam_carrier:
                self._send_cmd(CMD_JAM_CARRIER_OFF, expect=(EVT_ACK,), timeout=0.5)
            if self._jam_reflex:
                self._send_cmd(CMD_JAM_REFLEX_OFF, expect=(EVT_ACK,), timeout=0.5)
        except Exception:
            pass
        self._rx_running = False
        if self._rx_thread is not None:
            self._rx_thread.join(timeout=0.5)
        if self.handle is not None:
            try:
                self.handle.close()
            except Exception:
                pass
        self.handle = None

    # ------------------------------------------------------------------ KillerBee API
    def set_channel(self, channel, page=0):
        self.capabilities.require(KBCapabilities.SETCHAN)
        if page not in PAGE_CHAN_RANGE:
            raise KBInterfaceError("Unsupported page {0}".format(page))
        fw_page = page
        if fw_page != PAGE_2400_OQPSK:
            self.capabilities.require(KBCapabilities.FREQ_900)
        lo, hi = PAGE_CHAN_RANGE[fw_page]
        if not (lo <= channel <= hi):
            raise KBInterfaceError(
                "Channel {0} out of range for page {1} ({2}..{3})".format(
                    channel, page, lo, hi))

        if fw_page != self._page:
            self._send_cmd(CMD_SET_PAGE, bytes([fw_page]), expect=(EVT_ACK,))
            self._page = fw_page
        self._send_cmd(CMD_SET_CHANNEL, bytes([channel]), expect=(EVT_ACK,))
        self._channel = channel

    def sniffer_on(self, channel=None, page=0):
        self.capabilities.require(KBCapabilities.SNIFF)
        if channel is not None:
            self.set_channel(channel, page)
        # Promiscuous + hardware FCS check for normal sniffing
        self._send_cmd(CMD_SET_PROMISC, bytes([1]), expect=(EVT_ACK,))
        self._send_cmd(CMD_SET_AUTOCRC, bytes([1]), expect=(EVT_ACK,))
        self._send_cmd(CMD_SNIFF_START, expect=(EVT_ACK,))
        self._stream_open = True

    def sniffer_off(self):
        if not self._stream_open:
            return
        self._send_cmd(CMD_SNIFF_STOP, expect=(EVT_ACK,))
        self._stream_open = False

    def inject(self, packet, channel=None, count=1, delay=0, page=0):
        self.capabilities.require(KBCapabilities.INJECT)
        if isinstance(packet, str):
            packet = packet.encode("latin-1")
        if len(packet) < 1:
            raise KBInterfaceError("Empty packet")
        if len(packet) > 125:
            raise KBInterfaceError("Packet too long (max 125 bytes payload)")
        if channel is not None:
            self.set_channel(channel, page)

        flags = 0x01  # ask firmware to append HW FCS
        for _ in range(count):
            self._tx_done = None
            try:
                self._send_cmd(CMD_TX_FRAME, bytes([flags]) + packet,
                               expect=(EVT_ACK, EVT_TX_DONE))
            except KBInterfaceError as e:
                raise KBInterfaceError("Beehive TX failed: {0}".format(e))
            # Wait briefly for an unsolicited TX_DONE if firmware sent ACK
            # immediately. Skipping this is also fine; the CCA failure case
            # already surfaces as a NACK above.
            if delay:
                time.sleep(delay)

    def pnext(self, timeout=100):
        '''Return one received frame or None on timeout (microseconds).'''
        if not self._stream_open:
            self.sniffer_on()
        deadline = datetime.utcnow() + timedelta(microseconds=timeout)
        while datetime.utcnow() < deadline:
            with self._rx_lock:
                if self._rx_frames:
                    return self._rx_frames.pop(0)
            time.sleep(0.001)
        return None

    def jammer_on(self, channel=None, page=0):
        self.capabilities.require(KBCapabilities.PHYJAM)
        if channel is not None:
            self.set_channel(channel, page)
        self._send_cmd(CMD_JAM_CARRIER_ON, expect=(EVT_ACK,))
        self._jam_carrier = True

    def jammer_off(self, channel=None, page=0):
        if self._jam_carrier:
            self._send_cmd(CMD_JAM_CARRIER_OFF, expect=(EVT_ACK,))
            self._jam_carrier = False
        if self._jam_reflex:
            self._send_cmd(CMD_JAM_REFLEX_OFF, expect=(EVT_ACK,))
            self._jam_reflex = False

    def reflex_jam(self, threshold=2, channel=None, page=0):
        '''Enable reflexive jamming: TX a burst as soon as `threshold` PHY
        bytes have been received on the air. Used for selective denial of
        specific frame types (e.g. ZigBee ACKs).
        '''
        self.capabilities.require(KBCapabilities.PHYJAM_REFLEX)
        if channel is not None:
            self.set_channel(channel, page)
        if not (1 <= threshold <= 127):
            raise KBInterfaceError("Reflex threshold out of range (1..127)")
        self._send_cmd(CMD_JAM_REFLEX_ON, bytes([threshold]), expect=(EVT_ACK,))
        self._jam_reflex = True

    def set_sync(self, sync=0xA70F):
        '''Not supported by the RF Core in standard IEEE 802.15.4 PHY mode.'''
        self.capabilities.require(KBCapabilities.SET_SYNC)
        # Unreachable: capability is False; capabilities.require() raises.

    def ping(self, da, panid, sa, channel=None, page=0):
        '''Not implemented (matches dev_apimote behaviour).'''
        raise KBInterfaceError("ping() not implemented by Beehive driver")

    # ------------------------------------------------------------------ Internal RX decode
    @staticmethod
    def _decode_rx_frame(payload):
        # offset  size  field
        # 0       1     channel
        # 1       1     page
        # 2       2     RSSI (int16 LE, dBm)
        # 4       1     LQI
        # 5       1     flags  bit0=valid_fcs bit1=fcs_stripped bit2=ack_handled
        # 6       4     timestamp (uint32 LE)
        # 10      N     frame bytes
        if len(payload) < 10:
            return None
        channel = payload[0]
        page    = payload[1]
        rssi    = struct.unpack("<h", payload[2:4])[0]
        lqi     = payload[4]
        flags   = payload[5]
        ts      = struct.unpack("<I", payload[6:10])[0]
        frame   = payload[10:]

        valid_fcs = bool(flags & 0x01)
        fcs_stripped = bool(flags & 0x02)

        # KillerBee tools expect frame to INCLUDE FCS bytes. If firmware
        # stripped them after HW verification, append a recomputed FCS so
        # zbwireshark, zbdump etc. produce well-formed pcap output.
        if fcs_stripped:
            frame = frame + makeFCS(frame)

        result = {
            0: frame,
            1: valid_fcs,
            2: rssi,
            'bytes':    frame,
            'validcrc': valid_fcs,
            'rssi':     rssi,
            'lqi':      lqi,
            'dbm':      rssi,   # firmware already corrects to dBm
            'datetime': datetime.utcnow(),
            'location': None,
            'channel':  channel,
            'page':     page,
            'fw_ts':    ts,
        }
        return result
