/*
 * radio.h -- Beehive radio abstraction over TI SimpleLink RF Driver.
 *
 * Wraps:
 *   - 2.4 GHz IEEE 802.15.4 mode  (rfc_CMD_IEEE_RX / CMD_IEEE_TX / CMD_IEEE_CCA_REQ)
 *   - Sub-GHz Proprietary GFSK 200 kbps (CMD_PROP_RX_ADV / CMD_PROP_TX_ADV)
 *   - Sub-GHz LRM (Long Range Mode)
 *
 * Implemented by radio_ieee.c and radio_prop.c.
 */

#ifndef BEEHIVE_RADIO_H
#define BEEHIVE_RADIO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define BEEHIVE_MAX_FRAME       127     /* IEEE 802.15.4 PHY MTU */

/* Callback invoked from the RF Driver context for each received frame.
 * The driver core re-posts to its main thread before TX'ing on the UART. */
typedef void (*radio_rx_cb)(uint8_t channel,
                            uint8_t page,
                            int16_t rssi_dbm,
                            uint8_t lqi,
                            bool    valid_fcs,
                            bool    fcs_stripped,
                            uint32_t rat_ts,
                            const uint8_t *data,
                            size_t len);

/* Initialize subsystem. Must be called once at boot. */
int radio_init(radio_rx_cb cb);

/* Switch PHY page. Stops RX, reconfigures RF Core, starts RX again if it
 * was on. Returns 0 on success, NACK_* code on failure. */
int radio_set_page(uint8_t page);
uint8_t radio_get_page(void);

/* Switch channel within the current page. Returns 0 on success, NACK_*
 * code on failure. */
int radio_set_channel(uint8_t channel);
uint8_t radio_get_channel(void);

/* Set TX power in dBm. Caller should use values appropriate to the variant
 * (LP-CC1352P7-1: up to +20dBm on Sub-GHz, +5dBm on 2.4GHz). */
int radio_set_txpower(int8_t dbm);

/* Promiscuous mode toggle. When promiscuous, MAC-level address filtering
 * is disabled and all frames with valid PHY framing (passed CRC or not,
 * see auto_crc) are passed up. */
int radio_set_promiscuous(bool on);

/* Auto-CRC. When true, the radio core checks FCS in hardware and strips it
 * before passing to the callback (callback's fcs_stripped flag will be
 * set). When false, FCS bytes are passed up verbatim and validity is
 * indicated separately. */
int radio_set_autocrc(bool on);

/* Sniffer control. */
int radio_rx_on(void);
int radio_rx_off(void);

/* TX a raw PHY frame. If append_fcs is true, hardware appends FCS.
 * If skip_cca is true, transmits unconditionally; otherwise performs a
 * CCA and returns NACK_CCA_FAIL if the channel is busy. */
int radio_tx_frame(const uint8_t *data, size_t len,
                   bool append_fcs, bool skip_cca);

/* Constant-wave jamming on the current channel. */
int radio_jam_carrier_on(void);
int radio_jam_carrier_off(void);

/* Reflexive jamming. The radio enters a special mode in which receive of
 * `threshold` bytes (PHR + payload) triggers an immediate CW burst on the
 * same channel, drowning the frame. Used to selectively kill ACKs or
 * specific frame types matched by length. */
int radio_jam_reflex_on(uint8_t threshold);
int radio_jam_reflex_off(void);

/* Get IEEE EUI-64 from FCFG1 row. */
void radio_get_eui64(uint8_t out[8]);

#endif /* BEEHIVE_RADIO_H */
