/*
 * proto.h -- Beehive wire protocol constants
 *
 * MUST stay in sync with killerbee/dev_sl_beehive.py and PROTOCOL.md.
 */

#ifndef BEEHIVE_PROTO_H
#define BEEHIVE_PROTO_H

#include <stdint.h>
#include <stddef.h>

#define BEEHIVE_FW_MAJOR   1
#define BEEHIVE_FW_MINOR   0
#define BEEHIVE_FW_BUILD   1

/* Framing */
#define FRAME_DELIM     0x7E
#define FRAME_ESC       0x7D
#define ESC_XOR         0x20

#define MAX_PAYLOAD     250
#define MAX_RAW_FRAME   (2 + MAX_PAYLOAD + 2)            /* cmd|len|...|crc16 */
#define MAX_WIRE_FRAME  (1 + 2 * MAX_RAW_FRAME + 1)      /* worst-case escapes */

/* Host -> firmware */
#define CMD_PING               0x01
#define CMD_GET_INFO           0x02
#define CMD_RESET              0x03
#define CMD_SET_CHANNEL        0x10
#define CMD_SET_PAGE           0x11
#define CMD_SET_TXPOWER        0x12
#define CMD_SNIFF_START        0x20
#define CMD_SNIFF_STOP         0x21
#define CMD_TX_FRAME           0x30
#define CMD_JAM_CARRIER_ON     0x40
#define CMD_JAM_CARRIER_OFF    0x41
#define CMD_JAM_REFLEX_ON      0x42
#define CMD_JAM_REFLEX_OFF     0x43
#define CMD_SET_PROMISC        0x50
#define CMD_SET_AUTOCRC        0x51

/* Firmware -> host */
#define EVT_ACK                0x80
#define EVT_NACK               0x81
#define EVT_PONG               0x82
#define EVT_INFO               0x83
#define EVT_BOOT               0x84
#define EVT_RX_FRAME           0x90
#define EVT_TX_DONE            0x91
#define EVT_LOG                0xF0

/* NACK error codes */
#define NACK_UNKNOWN_CMD       0x01
#define NACK_BAD_PARAM         0x02
#define NACK_WRONG_STATE       0x03
#define NACK_RADIO_BUSY        0x04
#define NACK_FRAME_TOO_LONG    0x05
#define NACK_CCA_FAIL          0x06
#define NACK_NOT_SUPPORTED     0x07

/* Pages -- one per standardised band this firmware supports.
 *   0  2.4 GHz ISM (global)  IEEE 802.15.4 O-QPSK 250kbps, ch 11..26,
 *                            f = 2405 + 5*(ch-11) MHz
 *   1  EU 863-870 MHz        IEEE 802.15.4g SUN-FSK Mode 1, ch 0..33,
 *                            f = 863.125 MHz + 200 kHz*ch
 *   2  China 779-787 MHz     IEEE 802.15.4c band centres, ch 0..3,
 *                            f = 780 + 2*ch MHz (780/782/784/786).
 *                            NB: radio PHY is 2-GFSK (frequency match only;
 *                            does not demodulate native 4c O-QPSK/MPSK).
 *   3  US 902-928 MHz        IEEE 802.15.4 915 MHz band channel plan,
 *                            ch 0..9 (== IEEE channels 1..10),
 *                            f = 906 + 2*ch MHz (906/908/.../924).
 *                            PHY is 802.15.4g SUN 2-GFSK 200 kbps. The
 *                            CC1352P7 has no sub-GHz O-QPSK modem (O-QPSK
 *                            exists only on the 2.4 GHz PHY), so this is a
 *                            real, demodulable SUN-FSK page on the standard
 *                            US 915 MHz channel grid -- not native O-QPSK.
 *
 * Pages 1/2/3 all run on the one SDK-generated SUN 2-GFSK PHY
 * (RF_prop_fsk_200kbps), which spans the full 779-930 MHz sub-GHz band; the
 * driver retunes the synthesizer + front-end centre frequency per page.
 *
 *   4  Long Range (sub-GHz)  SimpleLink Long Range (SLR) 2.5 kbps 2-GFSK
 *                            (20 ksps, FEC 1:2, DSSS 1:4), ch 0..9 on the
 *                            US 915 MHz grid (f = 906 + 2*ch MHz). Distinct
 *                            SDK-generated PHY (RF_prop_lrm) for long-range
 *                            telemetry-style links; same 779-930 MHz front
 *                            end, retuned per page. */
#define PAGE_2400_OQPSK        0
#define PAGE_868_GFSK          1
#define PAGE_779_GFSK          2
#define PAGE_915_GFSK          3
#define PAGE_900_LRM           4

/* TX flags (first byte of CMD_TX_FRAME payload) */
#define TX_FLAG_APPEND_FCS     0x01
#define TX_FLAG_SKIP_CCA       0x02

/* RX flags (byte 5 of EVT_RX_FRAME payload) */
#define RX_FLAG_VALID_FCS      0x01
#define RX_FLAG_FCS_STRIPPED   0x02
#define RX_FLAG_ACK_HANDLED    0x04

/* CRC16/CCITT-FALSE */
uint16_t beehive_crc16(const uint8_t *p, size_t n);

/* Build a wire frame (with escapes + delimiters) into `out`. Returns
 * number of bytes written, or 0 on error.  `out` must be at least
 * MAX_WIRE_FRAME bytes long. */
size_t beehive_pack(uint8_t cmd, const uint8_t *payload, size_t len,
                    uint8_t *out, size_t out_cap);

/* Push one un-escaped byte into the decoder. When a full, CRC-valid frame
 * is assembled, `on_frame(cmd, payload, len)` is invoked.
 *
 * The decoder is reentrant w.r.t. itself but not thread-safe.
 */
typedef void (*beehive_on_frame_cb)(uint8_t cmd, const uint8_t *payload, size_t len);

typedef struct {
    uint8_t  buf[MAX_RAW_FRAME];
    uint16_t len;
    uint8_t  in_frame;
    uint8_t  escape;
    beehive_on_frame_cb cb;
} beehive_decoder_t;

void beehive_decoder_init(beehive_decoder_t *d, beehive_on_frame_cb cb);
void beehive_decoder_feed(beehive_decoder_t *d, uint8_t b);

#endif /* BEEHIVE_PROTO_H */
