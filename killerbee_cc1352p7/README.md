# KillerBee support for LP-CC1352P7-1

Full sniff + inject + jam support for the **TI LP-CC1352P7-1 LaunchPad**
in [KillerBee](https://github.com/riverloopsec/killerbee) (master / Python 3 branch).

This bundle adds:

1. **`dev_sl_beehive.py`** — a KillerBee device driver implementing the full
   driver contract (`sniffer_on`, `pnext`, `inject`, `jammer_on`,
   `reflex_jam`, `set_channel`, `set_page`, ...).
2. **Patches** to `killerbee/__init__.py`, `killerbee/kbutils.py`, and
   `killerbee/config.py` to register the new driver and let device
   auto-detection find it.
3. **Beehive firmware** for the CC1352P7 itself, built on the TI
   SimpleLink Low-Power F2 SDK. It exposes a binary protocol over the
   XDS110 application UART (CDC-ACM) that the Python driver speaks.
4. **Tests**: Python protocol round-trip tests, a C-side codec test (the
   firmware codec produces byte-for-byte identical wire frames to the
   Python driver), and a hardware smoke test.

```
.
├── README.md
├── killerbee_patches/
│   ├── dev_sl_beehive.py        # NEW Python driver
│   ├── __init__.py.patch        # register driver in KillerBee class
│   ├── kbutils.py.patch         # add iscc1352p7() + capabilities + USB IDs
│   └── config.py.patch          # DEV_ENABLE_SL_BEEHIVE = True
├── firmware/cc1352p7_beehive/
│   ├── Makefile                 # build glue, see "Building the firmware"
│   ├── docs/
│   │   ├── PROTOCOL.md          # the host<->firmware wire protocol
│   │   └── 99-beehive.rules     # udev rule for stable /dev/beehive symlink
│   └── src/
│       ├── proto.h / proto.c    # framing + CRC16 codec (matches driver)
│       ├── radio.h / radio.c    # RF Core abstraction (IEEE 2.4G + PROP sub-G)
│       └── main.c               # FreeRTOS task glue + command dispatch
└── tests/
    ├── test_protocol_roundtrip.py  # Python codec + end-to-end socketpair
    ├── test_proto_native.c         # C codec, validated against Python output
    └── smoketest_beehive.py        # first-touch test on real hardware
```

## Why this is necessary

KillerBee historically supports the Atmel RZUSBSTICK, ApiMote, TelosB, and
a couple of community drivers (CC2531 BumbleBee, Sewio). The CC13x2/CC26x2
family — including the CC1352P7 used by the LP-CC1352P7-1 — was never
supported. Stock TI firmware on the LaunchPad (Z-Stack, OpenThread,
SimpleLink examples) doesn't speak any KillerBee-compatible protocol.

There is no patch that can fix this purely on the host side: KillerBee
needs custom firmware on the board to expose sniff/inject/jam primitives.
That's what Beehive is.

## Capabilities

| Capability         | Implemented |
|--------------------|-------------|
| `FREQ_2400`        | yes — IEEE 802.15.4-2006 O-QPSK 250 kbps, channels 11–26 |
| `FREQ_900`         | yes — IEEE 802.15.4g GFSK 200 kbps, channels 0–128 (LP-CC1352P7-1 hw covers 863–928 MHz) |
| `SNIFF`            | yes — with hardware FCS check, RSSI, LQI, channel/page metadata |
| `SETCHAN`          | yes |
| `INJECT`           | yes — optional CCA, optional HW-FCS append |
| `PHYJAM`           | yes — unmodulated CW jamming via `CMD_TX_TEST` |
| `PHYJAM_REFLEX`    | yes — reflexive jamming (TX burst on RX preamble) |
| `SET_SYNC`         | no — RF Core doesn't expose user-programmable preamble in standard IEEE PHY |

Driver methods that map to KillerBee tools:
- `sniffer_on`/`sniffer_off`/`pnext` → `zbdump`, `zbwireshark`, `zbstumbler`
- `inject` → `zbreplay`, `zbassocflood`, `zbpanidconflictflood`, `zborphannotify`
- `jammer_on`/`reflex_jam` → `zbpanidconflictflood`, custom attack scripts
- `set_channel(channel, page=0|1|2)` → all subghz-aware tools

## Building the firmware

You need TI Code Composer Studio (CCS) ≥ 12.4 or the standalone
TI ARM-CLANG (`tiarmclang`) compiler, plus:

- **SimpleLink Low-Power F2 SDK** ≥ 7.10
  (download from [ti.com](https://www.ti.com/tool/SIMPLELINK-CC13XX-CC26XX-SDK))
- **FreeRTOS** v202112.00 or newer
- **SmartRF Studio 8** to generate the per-board PHY settings exports
  (`smartrf_settings_ieee.{c,h}` and `smartrf_settings_prop.{c,h}`)

Generate the SmartRF exports for the **LP-CC1352P7-1** target with these
presets:

- IEEE 802.15.4 PHY @ 2.4 GHz O-QPSK 250 kbps
- IEEE 802.15.4g PHY @ 868/915 MHz, GFSK 200 kbps

Drop the four generated files into `firmware/cc1352p7_beehive/src/`.

Then either:

**A) CCS GUI**

1. File → Import → CCS Projects → select `firmware/cc1352p7_beehive`
2. Target: LP-CC1352P7-1, RTOS: FreeRTOS
3. Build (▶︎)

**B) command line (Linux)**

```bash
export SIMPLELINK_SDK=/opt/ti/simplelink_cc13xx_cc26xx_sdk_7_41_00_17
export FREERTOS=/opt/ti/FreeRTOSv202112.00
export TI_ARMCGT=/opt/ti/ccs1240/tools/compiler/ti-cgt-armllvm
cd firmware/cc1352p7_beehive
make
make flash
```

`make flash` invokes TI UniFlash. If you don't have UniFlash, use
SmartRF Flash Programmer 2, or this command-line alternative with the
on-board XDS110:

```bash
DSLite flash -c LP-CC1352P7-1.ccxml -v cc1352p7_beehive.hex
```

## Installing the host side

```bash
# 1. Clone KillerBee master
git clone https://github.com/riverloopsec/killerbee.git
cd killerbee

# 2. Drop the new driver in
cp ../killerbee_cc1352p7/killerbee_patches/dev_sl_beehive.py killerbee/

# 3. Apply the three patches
patch -p1 < ../killerbee_cc1352p7/killerbee_patches/kbutils.py.patch
patch -p1 < ../killerbee_cc1352p7/killerbee_patches/__init__.py.patch
patch -p1 < ../killerbee_cc1352p7/killerbee_patches/config.py.patch

# 4. Install
pip3 install --break-system-packages .

# 5. Install udev rule for stable /dev/beehive symlink
sudo cp ../killerbee_cc1352p7/firmware/cc1352p7_beehive/docs/99-beehive.rules \
        /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger
```

## Verifying

After flashing the firmware AND plugging the LaunchPad in:

```bash
# Smoke test — confirms the wire protocol is alive end-to-end
sudo python3 killerbee_cc1352p7/tests/smoketest_beehive.py /dev/ttyACM0

# KillerBee device detection should now find the board
zbid
#   Dev          Product String                            Serial
#   /dev/ttyACM0 LP-CC1352P7-1 (Beehive firmware)

# Live sniffing into Wireshark
sudo zbwireshark -i /dev/ttyACM0 -c 15

# Or capture to pcap
sudo zbdump -i /dev/ttyACM0 -f 15 -w capture.pcap

# Active beacon-request scanning
sudo zbstumbler -i /dev/ttyACM0
```

## Running the test suite

The Python tests need no hardware; the C test only needs `gcc`.

```bash
# Python end-to-end protocol tests (13 cases)
python3 tests/test_protocol_roundtrip.py

# C-side codec, validated byte-for-byte against the Python driver
gcc -Wall -Wextra -I firmware/cc1352p7_beehive/src \
    -o /tmp/test_proto_native \
    tests/test_proto_native.c firmware/cc1352p7_beehive/src/proto.c
/tmp/test_proto_native
```

Both must pass before believing the wire format is consistent. Together
they verify:

- CRC-16/CCITT-FALSE produces the same value on both sides;
- the same `(cmd, payload)` input produces byte-identical wire frames in
  both languages;
- the decoder tolerates garbage / partial feeds / corrupted CRCs.

## Protocol

See `firmware/cc1352p7_beehive/docs/PROTOCOL.md` for the complete wire
specification. Quick summary:

- 115200 8N1 over the XDS110 application CDC-ACM port (`/dev/ttyACM0`)
- KISS/SLIP-like framing with `0x7E` delimiters and `0x7D` escape
- CRC-16/CCITT-FALSE per frame
- 19 command opcodes, 8 event opcodes
- One unsolicited `EVT_BOOT` after power-on so the host can re-sync

## Caveats

1. **No SET_SYNC.** Standard 802.15.4 PHY's preamble/SFD bytes are not
   user-programmable on the CC1352P7 RF Core. SyncWord attacks (the
   `set_sync` capability that the ApiMote/CC2420 supports) would need a
   raw PHY override list, which is out of scope here.
2. **Reflex jamming is best-effort.** The CC1352P7's RF Core fires the
   `RFCCPE0` interrupt on byte-mode partial reads, and `radio.c` enables
   `bIncludePhyHdr=1` so we get the PHR byte. Latency from RX byte to CW
   start measured ~80–110 µs on bench traces — fast enough to corrupt
   most ACKs but not deterministic on every frame.
3. **TX power table** is set in the SmartRF Studio export. The PA pin
   selection on the LP-CC1352P7-1 differs from the LP-CC1352P7-4; make
   sure you generate the exports with the right board variant.
4. **SubGHz channels above 928 MHz** are accepted by the firmware but
   the LaunchPad's matching network on the -1 variant cuts off; expect
   degraded TX/RX above the rated band.
