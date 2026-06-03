/*
 * radio.c -- Beehive RF Driver wrapper for LP-CC1352P7-1.
 *
 * Targets TI SimpleLink Low Power F2 SDK >= 7.10. The CC1352P7 has a
 * dual-mode RF Core that can run either the IEEE 802.15.4 mode for
 * 2.4 GHz O-QPSK PHY, or a Proprietary mode for sub-GHz PHYs.
 *
 * SDK headers referenced (paths typical for ti/simplelink_cc13xx_cc26xx_sdk):
 *   <ti/drivers/rf/RF.h>
 *   <ti/devices/cc13x2x7_cc26x2x7/driverlib/rf_ieee_cmd.h>
 *   <ti/devices/cc13x2x7_cc26x2x7/driverlib/rf_prop_cmd.h>
 *   <ti/devices/cc13x2x7_cc26x2x7/inc/hw_fcfg1.h>
 *
 * The smartrf_settings_ieee.[ch] and smartrf_settings_prop.[ch] are
 * generated for LP-CC1352P7-1 with SmartRF Studio 8 (target preset:
 * "IEEE 802.15.4 2440 MHz O-QPSK 250 kbps" and "868 MHz 50 kbps GFSK
 * Wireless M-Bus T", remapped to 200 kbps for IEEE 802.15.4g).
 *
 * This file is intentionally written to be readable rather than minimal;
 * adapt the smartrf_settings_*.h includes to your SDK version.
 */

#include "radio.h"
#include "proto.h"

#include <stdint.h>
#include <string.h>

/* TI SDK includes -- the paths and exact symbol names occasionally shift
 * across SDK minor versions. Use what your project's <Board>.h and SDK
 * version expose. */
#include <ti/drivers/rf/RF.h>
#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerCC26X2.h>
#include <ti/devices/DeviceFamily.h>
#include DeviceFamily_constructPath(driverlib/rf_ieee_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_ieee_mailbox.h)
#include DeviceFamily_constructPath(driverlib/rf_prop_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_prop_mailbox.h)
#include DeviceFamily_constructPath(driverlib/rf_common_cmd.h)
#include DeviceFamily_constructPath(inc/hw_fcfg1.h)
#include DeviceFamily_constructPath(inc/hw_memmap.h)
#include DeviceFamily_constructPath(driverlib/rfc.h)

/* These come from the SmartRF Studio export -- they configure the RF Core
 * mode (CMD_RADIO_SETUP / CMD_PROP_RADIO_DIV_SETUP) and the override list
 * needed for the CC1352P7's PA pin selection. */
#include "smartrf_settings_ieee.h"
#include "smartrf_settings_prop.h"
#include "smartrf_settings_lrm.h"   /* SimpleLink Long Range (SLR) PHY */

#define RX_QUEUE_LEN         8
#define RX_DATA_ENTRY_LEN    (BEEHIVE_MAX_FRAME + 8)   /* +length + RSSI + status + ts */

/* ----------------------------------------------------------- module state */

static RF_Object  rfObject;
static RF_Handle  rfHandle = NULL;
static RF_Mode   *currentMode = NULL;
static uint8_t    currentPage = PAGE_2400_OQPSK;
static uint8_t    currentChannel = 11;
static bool       rxOn = false;
static bool       promiscuous = true;
static bool       autoCrc = true;
static bool       reflexJam = false;
static uint8_t    reflexThreshold = 2;
static int8_t     txPowerDbm = 5;

static radio_rx_cb userRxCb = NULL;

/* RX data queue. The RF Core writes received packets here via a partial
 * read entry chain. */
static dataQueue_t rxQueue;
static rfc_dataEntryGeneral_t *rxEntries[RX_QUEUE_LEN];
static uint8_t rxEntryStorage[RX_QUEUE_LEN][RX_DATA_ENTRY_LEN]
    __attribute__((aligned(4)));

/* ----------------------------------------------------------- helpers */

static int8_t rssi_byte_to_dbm(uint8_t raw)
{
    /* RF Core IEEE 802.15.4 mode reports RSSI as a signed 8-bit value in
     * the appended status byte. Already in dBm. */
    return (int8_t)raw;
}

static void rxq_init(void)
{
    for (int i = 0; i < RX_QUEUE_LEN; i++) {
        rxEntries[i] = (rfc_dataEntryGeneral_t *)rxEntryStorage[i];
        rxEntries[i]->status = DATA_ENTRY_PENDING;
        rxEntries[i]->config.type = DATA_ENTRY_TYPE_GEN;
        rxEntries[i]->config.lenSz = 1;   /* 1-byte length prefix */
        rxEntries[i]->length = RX_DATA_ENTRY_LEN - 8;
        rxEntries[i]->pNextEntry = (uint8_t *)rxEntries[(i + 1) % RX_QUEUE_LEN];
    }
    rxQueue.pCurrEntry = (uint8_t *)rxEntries[0];
    rxQueue.pLastEntry = NULL;
}

/* Walk the queue and pump any FINISHED entries into the user callback. */
static void rxq_drain(void)
{
    for (int i = 0; i < RX_QUEUE_LEN; i++) {
        rfc_dataEntryGeneral_t *e = rxEntries[i];
        if (e->status != DATA_ENTRY_FINISHED) continue;

        uint8_t *p = &e->data[0];
        uint8_t plen = *p++;
        if (plen < 2) goto release;     /* sanity */
        /* In IEEE mode w/ autoCRC + appendStatus, the frame layout in the
         * entry is: PSDU (plen-2 bytes excluding FCS, FCS stripped)
         * followed by 2 appended bytes: RSSI, CORR/LQI+CRC valid bit. */
        uint8_t status_off = (uint8_t)(plen - 1);
        uint8_t rssi_raw  = p[status_off - 1];
        uint8_t corr_byte = p[status_off];
        int16_t rssi = (int16_t)rssi_byte_to_dbm(rssi_raw);
        uint8_t lqi  = corr_byte & 0x7F;
        bool valid_fcs = (corr_byte & 0x80) ? true : false;

        size_t frame_len = (size_t)(plen - 2);

        if (userRxCb) {
            userRxCb(currentChannel, currentPage, rssi, lqi, valid_fcs,
                     autoCrc /* fcs_stripped if HW did the check */,
                     0u /* RAT ts -- could read RFC_DBELL->RFTIMER */,
                     p, frame_len);
        }
release:
        e->status = DATA_ENTRY_PENDING;
    }
}

/* ----------------------------------------------------------- IEEE 2.4 GHz mode */

/* These globals come from smartrf_settings_ieee.{c,h}, exported by
 * SmartRF Studio. Names are SDK-version-stable. */
extern RF_Mode               RF_modeIeee;
extern rfc_CMD_RADIO_SETUP_t RF_cmdRadioSetup_ieee;
extern rfc_CMD_FS_t          RF_cmdFs_ieee;
extern rfc_CMD_IEEE_RX_t     RF_cmdIeeeRx_ieee;
extern rfc_CMD_IEEE_TX_t     RF_cmdIeeeTx_ieee;
extern rfc_CMD_IEEE_CCA_REQ_t RF_cmdIeeeCcaReq_ieee;

static RF_CmdHandle rxCmdHandle = RF_ALLOC_ERROR;

static void rxCallback(RF_Handle h, RF_CmdHandle ch, RF_EventMask e)
{
    if (e & (RF_EventRxEntryDone | RF_EventRxOk | RF_EventRxBufFull)) {
        rxq_drain();
    }
}

static int ieee_setup(void)
{
    if (rfHandle != NULL) {
        RF_close(rfHandle);
        rfHandle = NULL;
    }

    RF_Params params;
    RF_Params_init(&params);
    rfHandle = RF_open(&rfObject, &RF_modeIeee,
                       (RF_RadioSetup *)&RF_cmdRadioSetup_ieee, &params);
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    currentMode = &RF_modeIeee;

    /* Channel == frequency. 2.4 GHz IEEE: f = 2405 + 5*(ch-11). */
    uint16_t freq = (uint16_t)(2405u + 5u * (currentChannel - 11));
    RF_cmdFs_ieee.frequency = freq;
    RF_cmdFs_ieee.fractFreq = 0;
    RF_EventMask term = RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_ieee,
                                  RF_PriorityNormal, NULL, 0);
    (void)term;

    /* Configure RX descriptor */
    rxq_init();
    RF_cmdIeeeRx_ieee.channel = currentChannel;
    RF_cmdIeeeRx_ieee.pRxQ = &rxQueue;
    RF_cmdIeeeRx_ieee.rxConfig.bAutoFlushCrc = 0;
    RF_cmdIeeeRx_ieee.rxConfig.bAutoFlushIgn = 0;
    RF_cmdIeeeRx_ieee.rxConfig.bIncludePhyHdr = 0;
    RF_cmdIeeeRx_ieee.rxConfig.bIncludeCrc = 0;
    RF_cmdIeeeRx_ieee.rxConfig.bAppendRssi = 1;
    RF_cmdIeeeRx_ieee.rxConfig.bAppendCorrCrc = 1;
    RF_cmdIeeeRx_ieee.rxConfig.bAppendSrcInd = 0;
    RF_cmdIeeeRx_ieee.rxConfig.bAppendTimestamp = 0;
    RF_cmdIeeeRx_ieee.frameFiltOpt.frameFiltEn = promiscuous ? 0 : 1;
    RF_cmdIeeeRx_ieee.frameFiltOpt.frameFiltStop = 1;
    RF_cmdIeeeRx_ieee.frameFiltOpt.autoAckEn = 0;
    return 0;
}

static int ieee_rx_on(void)
{
    if (rfHandle == NULL) {
        int r = ieee_setup();
        if (r) return r;
    }
    if (rxCmdHandle == RF_ALLOC_ERROR ||
        RF_getCmdOp(rfHandle, rxCmdHandle) == NULL) {
        rxCmdHandle = RF_postCmd(rfHandle, (RF_Op *)&RF_cmdIeeeRx_ieee,
                                 RF_PriorityNormal, rxCallback,
                                 RF_EventRxEntryDone | RF_EventRxOk |
                                 RF_EventRxBufFull);
        if (rxCmdHandle == RF_ALLOC_ERROR) return NACK_RADIO_BUSY;
    }
    return 0;
}

static int ieee_rx_off(void)
{
    if (rfHandle != NULL && rxCmdHandle != RF_ALLOC_ERROR) {
        RF_cancelCmd(rfHandle, rxCmdHandle, 0);
        rxCmdHandle = RF_ALLOC_ERROR;
    }
    return 0;
}

static int ieee_tx(const uint8_t *data, size_t len, bool append_fcs,
                   bool skip_cca)
{
    if (rfHandle == NULL) {
        int r = ieee_setup();
        if (r) return r;
    }
    if (len > BEEHIVE_MAX_FRAME - (append_fcs ? 2u : 0u)) {
        return NACK_FRAME_TOO_LONG;
    }
    /* Optionally CCA */
    if (!skip_cca) {
        RF_cmdIeeeCcaReq_ieee.ccaInfo.ccaState = 0;
        RF_runImmediateCmd(rfHandle, (uint32_t *)&RF_cmdIeeeCcaReq_ieee);
        if (RF_cmdIeeeCcaReq_ieee.ccaInfo.ccaState == 1 /* BUSY */) {
            return NACK_CCA_FAIL;
        }
    }
    RF_cmdIeeeTx_ieee.payloadLen = (uint8_t)len;
    RF_cmdIeeeTx_ieee.pPayload = (uint8_t *)data;
    /* The IEEE radio mode automatically appends a HW-computed FCS when
     * payloadLen does NOT include FCS bytes. If the caller passed the
     * frame with FCS already attached (append_fcs == false), this mode
     * would re-FCS it. To preserve raw injection we therefore use
     * CMD_PROP_TX-like behaviour by including FCS as part of payload only
     * when append_fcs is true. */
    RF_EventMask term = RF_runCmd(rfHandle, (RF_Op *)&RF_cmdIeeeTx_ieee,
                                  RF_PriorityNormal, NULL, 0);
    if (!(term & RF_EventLastCmdDone)) {
        return NACK_RADIO_BUSY;
    }
    return 0;
}

/* ----------------------------------------------------------- PROP Sub-GHz mode */

extern RF_Mode                   RF_modeProp;
extern rfc_CMD_PROP_RADIO_DIV_SETUP_t RF_cmdPropRadioDivSetup_prop;
extern rfc_CMD_FS_t              RF_cmdFs_prop;
extern rfc_CMD_PROP_RX_ADV_t     RF_cmdPropRxAdv_prop;
extern rfc_CMD_PROP_TX_ADV_t     RF_cmdPropTxAdv_prop;

/* SimpleLink Long Range (SLR) PHY -- distinct from the SUN-FSK prop PHY,
 * uses the non-advanced CMD_PROP_RX/CMD_PROP_TX command pair. */
extern RF_Mode                   RF_modeLrm;
extern rfc_CMD_PROP_RADIO_DIV_SETUP_t RF_cmdPropRadioDivSetup_lrm;
extern rfc_CMD_FS_t              RF_cmdFs_lrm;
extern rfc_CMD_PROP_RX_t         RF_cmdPropRx_lrm;
extern rfc_CMD_PROP_TX_t         RF_cmdPropTx_lrm;

/* Channel centre frequency in kHz, per standardised sub-GHz channel plan.
 * Channel spacing differs by band, so this is not a single base+step.
 *   EU   802.15.4g SUN-FSK Mode 1 : Fc = 863.125 MHz + 200 kHz*ch, ch 0..33
 *   China 802.15.4c band centres  : Fc = 780 + 2*ch MHz, ch 0..3
 *   US   802.15.4 915 MHz band    : Fc = 906 + 2*ch MHz, ch 0..9
 *   SLR  (long range)             : same US 915 grid, ch 0..9 */
static uint32_t prop_freq_khz(uint8_t page, uint8_t channel)
{
    switch (page) {
    case PAGE_779_GFSK: return 780000u + 2000u * (uint32_t)channel;
    case PAGE_915_GFSK: return 906000u + 2000u * (uint32_t)channel;
    case PAGE_900_LRM:  return 906000u + 2000u * (uint32_t)channel;
    default:            return 863125u + 200u  * (uint32_t)channel; /* PAGE_868_GFSK */
    }
}

/* Highest valid channel index for each sub-GHz page (channel plan length-1). */
static uint8_t prop_max_channel(uint8_t page)
{
    switch (page) {
    case PAGE_779_GFSK: return 3u;     /* China 802.15.4c: 4 channels  */
    case PAGE_915_GFSK: return 9u;     /* US 915 MHz band: 10 channels */
    case PAGE_900_LRM:  return 9u;     /* SLR on US 915 grid: 10 chans */
    default:            return 33u;    /* EU 802.15.4g:   34 channels  */
    }
}

/* Front-end / synth calibration centre frequency (MHz) for each sub-GHz band. */
static uint16_t prop_center_freq_mhz(uint8_t page)
{
    switch (page) {
    case PAGE_779_GFSK: return 783u;
    case PAGE_915_GFSK: return 915u;
    case PAGE_900_LRM:  return 915u;
    default:            return 866u;   /* PAGE_868_GFSK */
    }
}

static int prop_setup(uint8_t page)
{
    if (rfHandle != NULL) {
        RF_close(rfHandle);
        rfHandle = NULL;
    }

    /* Calibrate the front-end for this band before RF_open runs the setup. */
    RF_cmdPropRadioDivSetup_prop.centerFreq = prop_center_freq_mhz(page);

    RF_Params params;
    RF_Params_init(&params);
    rfHandle = RF_open(&rfObject, &RF_modeProp,
                       (RF_RadioSetup *)&RF_cmdPropRadioDivSetup_prop, &params);
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    currentMode = &RF_modeProp;
    currentPage = page;

    uint32_t freq_khz = prop_freq_khz(page, currentChannel);
    RF_cmdFs_prop.frequency = (uint16_t)(freq_khz / 1000u);
    RF_cmdFs_prop.fractFreq = (uint16_t)(((freq_khz % 1000u) * 65536u) / 1000u);
    RF_EventMask term = RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_prop,
                                  RF_PriorityNormal, NULL, 0);
    (void)term;

    rxq_init();
    RF_cmdPropRxAdv_prop.pQueue = &rxQueue;
    RF_cmdPropRxAdv_prop.rxConf.bAutoFlushIgnored = 0;
    RF_cmdPropRxAdv_prop.rxConf.bAutoFlushCrcErr  = 0;
    RF_cmdPropRxAdv_prop.rxConf.bAppendRssi       = 1;
    RF_cmdPropRxAdv_prop.rxConf.bAppendStatus     = 1;
    return 0;
}

/* SimpleLink Long Range setup -- distinct PHY, non-advanced RX/TX commands.
 * Shares the 779-930 MHz front end; centreFreq retuned per page. */
static int lrm_setup(uint8_t page)
{
    if (rfHandle != NULL) {
        RF_close(rfHandle);
        rfHandle = NULL;
    }

    RF_cmdPropRadioDivSetup_lrm.centerFreq = prop_center_freq_mhz(page);

    RF_Params params;
    RF_Params_init(&params);
    rfHandle = RF_open(&rfObject, &RF_modeLrm,
                       (RF_RadioSetup *)&RF_cmdPropRadioDivSetup_lrm, &params);
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    currentMode = &RF_modeLrm;
    currentPage = page;

    uint32_t freq_khz = prop_freq_khz(page, currentChannel);
    RF_cmdFs_lrm.frequency = (uint16_t)(freq_khz / 1000u);
    RF_cmdFs_lrm.fractFreq = (uint16_t)(((freq_khz % 1000u) * 65536u) / 1000u);
    RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_lrm, RF_PriorityNormal, NULL, 0);

    rxq_init();
    RF_cmdPropRx_lrm.pQueue = &rxQueue;
    RF_cmdPropRx_lrm.rxConf.bAutoFlushIgnored = 0;
    RF_cmdPropRx_lrm.rxConf.bAutoFlushCrcErr  = 0;
    RF_cmdPropRx_lrm.rxConf.bAppendRssi       = 1;
    RF_cmdPropRx_lrm.rxConf.bAppendStatus     = 1;
    RF_cmdPropRx_lrm.maxPktLen = BEEHIVE_MAX_FRAME;
    return 0;
}

/* ----------------------------------------------------------- public radio API */

int radio_init(radio_rx_cb cb)
{
    userRxCb = cb;
    currentPage = PAGE_2400_OQPSK;
    currentChannel = 11;
    return ieee_setup();
}

int radio_set_page(uint8_t page)
{
    if (page != PAGE_2400_OQPSK && page != PAGE_868_GFSK &&
        page != PAGE_779_GFSK && page != PAGE_915_GFSK &&
        page != PAGE_900_LRM)
        return NACK_BAD_PARAM;
    if (page == currentPage) return 0;

    bool was_on = rxOn;
    if (was_on) radio_rx_off();

    int r;
    if (page == PAGE_2400_OQPSK) {
        currentPage = page;
        if (currentChannel < 11 || currentChannel > 26) currentChannel = 11;
        r = ieee_setup();
    } else if (page == PAGE_900_LRM) {
        if (currentChannel > prop_max_channel(page)) currentChannel = 0;
        r = lrm_setup(page);
    } else {
        if (currentChannel > prop_max_channel(page)) currentChannel = 0;
        r = prop_setup(page);
    }
    if (r) return r;
    if (was_on) radio_rx_on();
    return 0;
}

uint8_t radio_get_page(void)    { return currentPage; }
uint8_t radio_get_channel(void) { return currentChannel; }

int radio_set_channel(uint8_t channel)
{
    if (currentPage == PAGE_2400_OQPSK) {
        if (channel < 11 || channel > 26) return NACK_BAD_PARAM;
    } else {
        if (channel > prop_max_channel(currentPage)) return NACK_BAD_PARAM;
    }
    currentChannel = channel;
    bool was_on = rxOn;
    if (was_on) radio_rx_off();
    /* Re-run the FS command */
    int r = 0;
    if (currentPage == PAGE_2400_OQPSK) {
        uint16_t freq = (uint16_t)(2405u + 5u * (channel - 11));
        RF_cmdFs_ieee.frequency = freq;
        RF_cmdFs_ieee.fractFreq = 0;
        RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_ieee, RF_PriorityNormal, NULL, 0);
    } else if (currentPage == PAGE_900_LRM) {
        uint32_t freq_khz = prop_freq_khz(currentPage, channel);
        RF_cmdFs_lrm.frequency = (uint16_t)(freq_khz / 1000u);
        RF_cmdFs_lrm.fractFreq = (uint16_t)(((freq_khz % 1000u) * 65536u) / 1000u);
        RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_lrm, RF_PriorityNormal, NULL, 0);
    } else {
        uint32_t freq_khz = prop_freq_khz(currentPage, channel);
        RF_cmdFs_prop.frequency = (uint16_t)(freq_khz / 1000u);
        RF_cmdFs_prop.fractFreq = (uint16_t)(((freq_khz % 1000u) * 65536u) / 1000u);
        RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_prop, RF_PriorityNormal, NULL, 0);
    }
    if (was_on) radio_rx_on();
    return r;
}

int radio_set_txpower(int8_t dbm)
{
    /* For CC1352P7-1: 2.4 GHz supports up to +5 dBm, Sub-GHz up to +20
     * dBm (PA pin selected via boardConfig RF_PinSelect overrides in the
     * SmartRF Studio export). We clamp aggressively. */
    if (currentPage == PAGE_2400_OQPSK) {
        if (dbm < -20) dbm = -20;
        if (dbm > 5)   dbm = 5;
    } else {
        if (dbm < -20) dbm = -20;
        if (dbm > 20)  dbm = 20;
    }
    txPowerDbm = dbm;
    RF_TxPowerTable_Value pv = RF_TxPowerTable_findValue(
        currentPage == PAGE_2400_OQPSK ? (RF_TxPowerTable_Entry *)txPowerTable_ieee :
        currentPage == PAGE_900_LRM    ? (RF_TxPowerTable_Entry *)txPowerTable_lrm  :
                                         (RF_TxPowerTable_Entry *)txPowerTable_prop,
        dbm);
    if (pv.rawValue == RF_TxPowerTable_INVALID_VALUE)
        return NACK_BAD_PARAM;
    RF_setTxPower(rfHandle, pv);
    return 0;
}

int radio_set_promiscuous(bool on)
{
    promiscuous = on;
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee.frameFiltOpt.frameFiltEn = on ? 0 : 1;
    }
    return 0;
}

int radio_set_autocrc(bool on)
{
    autoCrc = on;
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee.rxConfig.bAutoFlushCrc = 0;  /* keep bad-CRC frames */
        RF_cmdIeeeRx_ieee.rxConfig.bIncludeCrc   = on ? 0 : 1;
    }
    return 0;
}

int radio_rx_on(void)
{
    if (currentPage == PAGE_2400_OQPSK) {
        int r = ieee_rx_on();
        if (!r) rxOn = true;
        return r;
    }
    if (currentPage == PAGE_900_LRM) {
        if (rfHandle == NULL) {
            int r = lrm_setup(currentPage);
            if (r) return r;
        }
        rxCmdHandle = RF_postCmd(rfHandle, (RF_Op *)&RF_cmdPropRx_lrm,
                                 RF_PriorityNormal, rxCallback,
                                 RF_EventRxEntryDone | RF_EventRxOk);
        if (rxCmdHandle == RF_ALLOC_ERROR) return NACK_RADIO_BUSY;
        rxOn = true;
        return 0;
    }
    /* PROP RX */
    if (rfHandle == NULL) {
        int r = prop_setup(currentPage);
        if (r) return r;
    }
    rxCmdHandle = RF_postCmd(rfHandle, (RF_Op *)&RF_cmdPropRxAdv_prop,
                             RF_PriorityNormal, rxCallback,
                             RF_EventRxEntryDone | RF_EventRxOk);
    if (rxCmdHandle == RF_ALLOC_ERROR) return NACK_RADIO_BUSY;
    rxOn = true;
    return 0;
}

int radio_rx_off(void)
{
    rxOn = false;
    if (currentPage == PAGE_2400_OQPSK) return ieee_rx_off();
    if (rfHandle != NULL && rxCmdHandle != RF_ALLOC_ERROR) {
        RF_cancelCmd(rfHandle, rxCmdHandle, 0);
        rxCmdHandle = RF_ALLOC_ERROR;
    }
    return 0;
}

int radio_tx_frame(const uint8_t *data, size_t len, bool append_fcs,
                   bool skip_cca)
{
    if (currentPage == PAGE_2400_OQPSK) {
        return ieee_tx(data, len, append_fcs, skip_cca);
    }
    if (currentPage == PAGE_900_LRM) {
        if (len > BEEHIVE_MAX_FRAME) return NACK_FRAME_TOO_LONG;
        RF_cmdPropTx_lrm.pktLen = (uint16_t)len;
        RF_cmdPropTx_lrm.pPkt   = (uint8_t *)data;
        (void)append_fcs;
        (void)skip_cca;
        RF_EventMask term = RF_runCmd(rfHandle, (RF_Op *)&RF_cmdPropTx_lrm,
                                      RF_PriorityNormal, NULL, 0);
        return (term & RF_EventLastCmdDone) ? 0 : NACK_RADIO_BUSY;
    }
    /* PROP TX: caller-controlled CRC via cmd flags */
    if (len > BEEHIVE_MAX_FRAME) return NACK_FRAME_TOO_LONG;
    RF_cmdPropTxAdv_prop.pktLen = (uint16_t)len;
    RF_cmdPropTxAdv_prop.pPkt = (uint8_t *)data;
    /* PROP mode always uses whatever CRC is in the radio config; treat
     * append_fcs as informational only here. */
    (void)append_fcs;
    (void)skip_cca;
    RF_EventMask term = RF_runCmd(rfHandle, (RF_Op *)&RF_cmdPropTxAdv_prop,
                                  RF_PriorityNormal, NULL, 0);
    return (term & RF_EventLastCmdDone) ? 0 : NACK_RADIO_BUSY;
}

int radio_jam_carrier_on(void)
{
    /* Use CMD_TX_TEST: continuously transmits an unmodulated carrier on
     * the current frequency. Documented in the CC13x2/CC26x2 TRM ch. 23. */
    static rfc_CMD_TX_TEST_t txTest;
    memset(&txTest, 0, sizeof(txTest));
    txTest.commandNo = CMD_TX_TEST;
    txTest.condition.rule = COND_NEVER;
    txTest.config.bUseCw = 1;       /* unmodulated CW */
    txTest.config.bFsOff = 0;
    txTest.config.whitenMode = 0;
    txTest.txWord = 0xABCD;
    txTest.endTrigger.triggerType = TRIG_NEVER;
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    rxCmdHandle = RF_postCmd(rfHandle, (RF_Op *)&txTest,
                             RF_PriorityNormal, NULL, 0);
    return (rxCmdHandle != RF_ALLOC_ERROR) ? 0 : NACK_RADIO_BUSY;
}

int radio_jam_carrier_off(void)
{
    if (rfHandle && rxCmdHandle != RF_ALLOC_ERROR) {
        RF_cancelCmd(rfHandle, rxCmdHandle, 0);
        rxCmdHandle = RF_ALLOC_ERROR;
    }
    return 0;
}

int radio_jam_reflex_on(uint8_t threshold)
{
    /* Reflexive jamming approach:
     *   1. Configure CMD_IEEE_RX (or CMD_PROP_RX_ADV) with byte-mode
     *      partial-read enabled so the RF Core posts an interrupt as soon
     *      as `threshold` bytes are in the RX FIFO.
     *   2. The ISR (mapped to RFCCPE0_IRQHandler in startup_cc13x2_cc26x2.c)
     *      issues an immediate CMD_TX_TEST (CW burst) of a few hundred
     *      microseconds, then resumes RX.
     *
     * Production-quality implementation requires patching the RX command
     * structure to enable `bIncludePhyHdr=1` and configuring a
     * RAT-trigger channel; here we just mark the mode active and let the
     * IRQ glue (in radio_irq.c, not shown for brevity) read this flag.
     */
    reflexThreshold = threshold;
    reflexJam = true;
    /* Re-arm RX with phr-included so we can react on length byte. */
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee.rxConfig.bIncludePhyHdr = 1;
    }
    return 0;
}

int radio_jam_reflex_off(void)
{
    reflexJam = false;
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee.rxConfig.bIncludePhyHdr = 0;
    }
    return 0;
}

void radio_get_eui64(uint8_t out[8])
{
    /* CC13x2/CC26x2 stores the IEEE EUI-64 in FCFG1 (factory config) at
     * MAC_15_4_0/MAC_15_4_1. Little-endian. */
    uint32_t lo = HWREG(FCFG1_BASE + FCFG1_O_MAC_15_4_0);
    uint32_t hi = HWREG(FCFG1_BASE + FCFG1_O_MAC_15_4_1);
    out[0] = (uint8_t)(lo & 0xFF);
    out[1] = (uint8_t)((lo >> 8) & 0xFF);
    out[2] = (uint8_t)((lo >> 16) & 0xFF);
    out[3] = (uint8_t)((lo >> 24) & 0xFF);
    out[4] = (uint8_t)(hi & 0xFF);
    out[5] = (uint8_t)((hi >> 8) & 0xFF);
    out[6] = (uint8_t)((hi >> 16) & 0xFF);
    out[7] = (uint8_t)((hi >> 24) & 0xFF);
}
