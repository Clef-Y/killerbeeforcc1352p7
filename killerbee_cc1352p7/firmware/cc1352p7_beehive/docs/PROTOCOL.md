# Beehive Wire Protocol (host ↔ CC1352P7 firmware)

KillerBee driver `dev_sl_beehive.py` and the CC1352P7 firmware communicate
over the XDS110 CDC-ACM serial port (`/dev/ttyACM0`, 115200 8N1, no flow
control). The protocol is byte-oriented, framed, and reliable enough for
sniffing/injection use.

## Framing

A KISS-like / SLIP-like framing is used. Every frame on the wire is:

```
0x7E  <ESCAPED_PAYLOAD>  0x7E
```

Inside `<ESCAPED_PAYLOAD>`:

- `0x7E` is escaped as `0x7D 0x5E`
- `0x7D` is escaped as `0x7D 0x5D`

`0x7E` only ever appears as a frame delimiter; receivers resynchronize on it
trivially after garbage / reboot.

## Payload layout (un-escaped)

```
+------+------+-----------------+------+------+
| CMD  | LEN  |   PAYLOAD ...   | CRC16 (LSB MSB) |
+------+------+-----------------+------+------+
```

- `CMD`  : 1 byte command/event opcode
- `LEN`  : 1 byte length of PAYLOAD (0..250)
- `CRC16`: CRC-16/CCITT-FALSE over `CMD || LEN || PAYLOAD`
          (poly 0x1021, init 0xFFFF, no reflect, no xorout)

Maximum un-escaped payload is 254 bytes (cmd+len+250+2 CRC). After escaping
plus the two 0x7E delimiters, the worst case is ~512 bytes per wire frame.

## Host → firmware commands

| Op   | Name                | PAYLOAD                                                              | Response                |
|------|---------------------|----------------------------------------------------------------------|-------------------------|
| 0x01 | CMD_PING            | (none)                                                               | EVT_ACK or EVT_PONG     |
| 0x02 | CMD_GET_INFO        | (none)                                                               | EVT_INFO                |
| 0x03 | CMD_RESET           | (none)                                                               | EVT_ACK (then reboot)   |
| 0x10 | CMD_SET_CHANNEL     | 1 byte channel (11..26 for 2.4G; 0..128 for sub-GHz pages)           | EVT_ACK or EVT_NACK     |
| 0x11 | CMD_SET_PAGE        | 1 byte page (0=2.4G O-QPSK, 1=Sub-GHz GFSK 200kbps, 2=Sub-GHz LRM)   | EVT_ACK or EVT_NACK     |
| 0x12 | CMD_SET_TXPOWER     | 1 byte signed dBm (-10..+20, P-amp aware)                            | EVT_ACK or EVT_NACK     |
| 0x20 | CMD_SNIFF_START     | (none)                                                               | EVT_ACK                 |
| 0x21 | CMD_SNIFF_STOP      | (none)                                                               | EVT_ACK                 |
| 0x30 | CMD_TX_FRAME        | 1 byte flags + N bytes frame (no FCS; FW appends if flags&0x01)      | EVT_TX_DONE or EVT_NACK |
| 0x40 | CMD_JAM_CARRIER_ON  | (none) — unmodulated CW on current channel                           | EVT_ACK                 |
| 0x41 | CMD_JAM_CARRIER_OFF | (none)                                                               | EVT_ACK                 |
| 0x42 | CMD_JAM_REFLEX_ON   | 1 byte: trigger threshold bytes received before counter-TX           | EVT_ACK                 |
| 0x43 | CMD_JAM_REFLEX_OFF  | (none)                                                               | EVT_ACK                 |
| 0x50 | CMD_SET_PROMISC     | 1 byte (0=normal/addr-filtered, 1=promiscuous, accept all)           | EVT_ACK                 |
| 0x51 | CMD_SET_AUTOCRC     | 1 byte (0=raw FCS bytes left to caller, 1=hw-computed FCS appended)  | EVT_ACK                 |

`CMD_TX_FRAME` flags byte:
  bit0 = 1: firmware appends FCS (hardware-computed) — caller did NOT include it
  bit0 = 0: caller passes complete frame WITH FCS bytes already at the end
  bit1 = 1: skip CCA before TX (force transmit)

## Firmware → host events

| Op   | Name           | PAYLOAD                                                                              |
|------|----------------|--------------------------------------------------------------------------------------|
| 0x80 | EVT_ACK        | 1 byte echoed CMD opcode                                                             |
| 0x81 | EVT_NACK       | 1 byte echoed CMD + 1 byte error code (see below)                                    |
| 0x82 | EVT_PONG       | (none) — sent in response to PING (alternative to plain ACK)                         |
| 0x83 | EVT_INFO       | "BEEHIVE\0" + 1 byte major + 1 byte minor + 4 byte build + 8 byte IEEE EUI-64        |
| 0x84 | EVT_BOOT       | sent unsolicited once on power-on. Same payload as EVT_INFO.                         |
| 0x90 | EVT_RX_FRAME   | see below                                                                            |
| 0x91 | EVT_TX_DONE    | 1 byte status (0=ok, 1=CCA fail, 2=other)                                            |
| 0xF0 | EVT_LOG        | UTF-8 text, for debugging only                                                       |

### EVT_RX_FRAME payload

```
offset  size  field
0       1     channel
1       1     page
2       2     RSSI (int16 LE, dBm; firmware-corrected, not raw)
4       1     LQI / correlation (uint8, 0..255)
5       1     flags  bit0=valid_fcs  bit1=fcs_stripped  bit2=ack_handled
6       4     timestamp (uint32 LE, RAT 4 MHz ticks, free-running)
10      N     frame bytes
```

If `flags.bit1=fcs_stripped` is set, the trailing 2 FCS bytes have been
removed by firmware (because they were checked in hardware). The driver may
still want to reattach a fake-but-correct FCS for downstream consumers such
as Wireshark.

## Error codes (EVT_NACK)

| Code | Meaning                                |
|------|----------------------------------------|
| 0x01 | Unknown command                        |
| 0x02 | Bad parameter (e.g. channel out of range) |
| 0x03 | Wrong state (e.g. TX while jamming)    |
| 0x04 | Radio busy / RF Core error             |
| 0x05 | Frame too long                         |
| 0x06 | CCA failed (also reported via TX_DONE) |
| 0x07 | Not supported by current page          |

## Channel/page model

- Page 0 (default): IEEE 802.15.4-2006 2.4 GHz O-QPSK 250kbps, channels 11–26
- Page 1: IEEE 802.15.4g sub-GHz GFSK 200 kbps, channels 0..128
          (CC1352P7-1: 863–928 MHz subset usable, others NACKed)
- Page 2: IEEE 802.15.4g sub-GHz LR mode (CSS), channels 0..128

Killerbee's `KBCapabilities.FREQ_900` and `FREQ_2400` map to pages 1 and 0.

## CRC implementation

```c
uint16_t crc16_ccitt_false(const uint8_t *p, size_t n) {
    uint16_t crc = 0xFFFF;
    while (n--) {
        crc ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++)
            crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : (crc << 1);
    }
    return crc;
}
```

Same algorithm in Python:

```python
def crc16_ccitt_false(buf):
    crc = 0xFFFF
    for b in buf:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc
```

## Sequencing / synchronization

- After power-on, the firmware emits one **unsolicited EVT_BOOT** so the host
  can detect a reset. The driver discards events until it sees BOOT or a
  successful PING reply.
- The driver MUST tolerate interleaved EVT_RX_FRAME events between command
  send and command reply (sniffer runs continuously when armed).
- Commands are serialized by the driver: it never sends a new command before
  the previous one is acknowledged.

## USB endpoint

The XDS110 on LP-CC1352P7-1 exposes two CDC-ACM ports. Beehive uses the
**Application/User UART** (the second one, typically `/dev/ttyACM0` after the
JTAG/auxiliary port). On Linux, the udev rules in
`firmware/cc1352p7_beehive/docs/99-beehive.rules` set
`SUBSYSTEM=="tty", ATTRS{idVendor}=="0451", ATTRS{idProduct}=="bef3",
SYMLINK+="beehive%n"`.
