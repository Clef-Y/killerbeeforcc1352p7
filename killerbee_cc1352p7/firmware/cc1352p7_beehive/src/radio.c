/*
 * radio.c -- Beehive RF Driver wrapper for LP-CC1352P7-1.
 *
 * Multi-PHY:
 *   PHY 1: IEEE 802.15.4 2.4 GHz O-QPSK 250 kbps
 *   PHY 2: 802.15.4g sub-GHz SUN 2-GFSK 200 kbps (779-930 MHz)
 *   PHY 3: SimpleLink Long Range (SLR) sub-GHz 2-GFSK 2.5 kbps
 *
 * All radio symbol definitions (RF_Mode, cmd structs, overrides, txPower
 * tables) come from SysConfig-generated ti_radio_config.{c,h}.
 */

#include "radio.h"
#include "proto.h"

#include <stdint.h>
#include <string.h>

#include <ti/drivers/rf/RF.h>
#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerCC26X2.h>
#include <ti/devices/DeviceFamily.h>
#include DeviceFamily_constructPath(driverlib/rf_ieee_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_ieee_mailbox.h)
#include DeviceFamily_constructPath(driverlib/rf_prop_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_prop_mailbox.h)
#include DeviceFamily_constructPath(driverlib/rf_common_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_data_entry.h)
#include DeviceFamily_constructPath(inc/hw_fcfg1.h)
#include DeviceFamily_constructPath(inc/hw_memmap.h)

#include "ti_radio_config.h"   /* generated: declares all RF symbols */

#include <ti/drivers/GPIO.h>
#include "ti_drivers_config.h"

/* Red LED (DIO6) = "radio busy": lit while a page switch reconfigures the RF
 * core (RF_close + RF_open). The green heartbeat (main.c) shows radio status. */

#define RX_QUEUE_LEN         8
#define RX_DATA_ENTRY_LEN    (BEEHIVE_MAX_FRAME + 8)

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

static dataQueue_t rxQueue;
static rfc_dataEntryGeneral_t *rxEntries[RX_QUEUE_LEN];
static uint8_t rxEntryStorage[RX_QUEUE_LEN][RX_DATA_ENTRY_LEN]
    __attribute__((aligned(4)));

static RF_CmdHandle rxCmdHandle = RF_ALLOC_ERROR;

/* ----------------------------------------------------------- RX queue */

static int8_t rssi_byte_to_dbm(uint8_t raw)
{
    return (int8_t)raw;
}

static void rxq_init(void)
{
    for (int i = 0; i < RX_QUEUE_LEN; i++) {
        rxEntries[i] = (rfc_dataEntryGeneral_t *)rxEntryStorage[i];
        rxEntries[i]->status = DATA_ENTRY_PENDING;
        rxEntries[i]->config.type = DATA_ENTRY_TYPE_GEN;
        rxEntries[i]->config.lenSz = 1;
        rxEntries[i]->length = RX_DATA_ENTRY_LEN - 8;
        rxEntries[i]->pNextEntry = (uint8_t *)rxEntries[(i + 1) % RX_QUEUE_LEN];
    }
    rxQueue.pCurrEntry = (uint8_t *)rxEntries[0];
    rxQueue.pLastEntry = NULL;
}

static void rxq_drain(void)
{
    for (int i = 0; i < RX_QUEUE_LEN; i++) {
        rfc_dataEntryGeneral_t *e = rxEntries[i];
        if (e->status != DATA_ENTRY_FINISHED) continue;

        uint8_t *p = (uint8_t *)e + sizeof(rfc_dataEntryGeneral_t);
        uint8_t plen = *p++;
        if (plen < 2) goto release;

        uint8_t status_off = (uint8_t)(plen - 1);
        uint8_t rssi_raw  = p[status_off - 1];
        uint8_t corr_byte = p[status_off];
        int16_t rssi = (int16_t)rssi_byte_to_dbm(rssi_raw);
        uint8_t lqi  = corr_byte & 0x7F;
        bool valid_fcs = (corr_byte & 0x80) ? true : false;
        size_t frame_len = (size_t)(plen - 2);

        if (userRxCb) {
            userRxCb(currentChannel, currentPage, rssi, lqi, valid_fcs,
                     autoCrc, 0u, p, frame_len);
        }
release:
        e->status = DATA_ENTRY_PENDING;
    }
}

static void rxCallback(RF_Handle h, RF_CmdHandle ch, RF_EventMask e)
{
    (void)h; (void)ch;
    if (e & (RF_EventRxEntryDone | RF_EventRxOk | RF_EventRxBufFull)) {
        rxq_drain();
    }
}

/* ----------------------------------------------------------- IEEE 2.4 GHz */

static int ieee_setup(void)
{
    if (rfHandle != NULL) {
        RF_close(rfHandle);
        rfHandle = NULL;
    }

    RF_Params params;
    RF_Params_init(&params);
    rfHandle = RF_open(&rfObject, &RF_prop_ieee154,
                       (RF_RadioSetup *)&RF_cmdRadioSetup_ieee154, &params);
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    currentMode = &RF_prop_ieee154;

    /* 2.4 GHz IEEE: f = 2405 + 5*(ch-11) MHz */
    uint16_t freq = (uint16_t)(2405u + 5u * (currentChannel - 11));
    RF_cmdFs_ieee154.frequency = freq;
    RF_cmdFs_ieee154.fractFreq = 0;
    RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_ieee154, RF_PriorityNormal, NULL, 0);

    rxq_init();
    RF_cmdIeeeRx_ieee154.channel = currentChannel;
    RF_cmdIeeeRx_ieee154.pRxQ = &rxQueue;
    RF_cmdIeeeRx_ieee154.rxConfig.bAutoFlushCrc = 0;
    RF_cmdIeeeRx_ieee154.rxConfig.bAutoFlushIgn = 0;
    RF_cmdIeeeRx_ieee154.rxConfig.bIncludePhyHdr = 0;
    RF_cmdIeeeRx_ieee154.rxConfig.bIncludeCrc = 0;
    RF_cmdIeeeRx_ieee154.rxConfig.bAppendRssi = 1;
    RF_cmdIeeeRx_ieee154.rxConfig.bAppendCorrCrc = 1;
    RF_cmdIeeeRx_ieee154.rxConfig.bAppendSrcInd = 0;
    RF_cmdIeeeRx_ieee154.rxConfig.bAppendTimestamp = 0;
    RF_cmdIeeeRx_ieee154.frameFiltOpt.frameFiltEn = promiscuous ? 0 : 1;
    RF_cmdIeeeRx_ieee154.frameFiltOpt.frameFiltStop = 1;
    RF_cmdIeeeRx_ieee154.frameFiltOpt.autoAckEn = 0;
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
        rxCmdHandle = RF_postCmd(rfHandle, (RF_Op *)&RF_cmdIeeeRx_ieee154,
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

/* Static TX payload buffer — copied before RF_postCmd so dec.buf can
 * be reused immediately; size is the max frame (no FCS appended here). */
static uint8_t s_txBuf[BEEHIVE_MAX_FRAME];

static int ieee_tx(const uint8_t *data, size_t len, bool append_fcs,
                   bool skip_cca)
{
    if (len > BEEHIVE_MAX_FRAME - (append_fcs ? 2u : 0u))
        return NACK_FRAME_TOO_LONG;
    (void)skip_cca;
    (void)append_fcs;

    /* Close + reopen to guarantee a clean RF driver state after any
     * previous RX cancel or stale session. ieee_setup re-runs
     * radio-setup AND CMD_FS so the synthesizer is locked. */
    int r = ieee_setup();   /* ieee_setup closes first if rfHandle != NULL */
    if (r) return r;

    memcpy(s_txBuf, data, len);
    RF_cmdIeeeTx_ieee154.status     = 0;
    RF_cmdIeeeTx_ieee154.payloadLen = (uint8_t)len;
    RF_cmdIeeeTx_ieee154.pPayload   = s_txBuf;

    /* CMD_IEEE_TX is a FOREGROUND IEEE radio operation: schedule it and pend
     * on RF_EventLastFGCmdDone. A stand-alone IEEE op signals FG-done (not
     * RF_EventLastCmdDone), so the old RF_postCmd/RF_runCmd-on-LastCmdDone
     * never completed -- it left the RF core non-idle and wedged the next
     * RF_close (page switch). This blocks only for the (short) TX duration. */
    RF_ScheduleCmdParams schParams;
    RF_ScheduleCmdParams_init(&schParams);
    RF_CmdHandle h = RF_scheduleCmd(rfHandle, (RF_Op *)&RF_cmdIeeeTx_ieee154,
                                    &schParams, NULL, RF_EventLastFGCmdDone);
    if (h == RF_ALLOC_ERROR) return NACK_RADIO_BUSY;
    RF_EventMask term = RF_pendCmd(rfHandle, h, RF_EventLastFGCmdDone);
    return (term & RF_EventLastFGCmdDone) ? 0 : NACK_RADIO_BUSY;
}

/* ----------------------------------------------------------- PROP sub-GHz */

/* Channel centre frequency in kHz, per standardised sub-GHz channel plan.
 * Channel spacing differs by band, so this is not a single base+step.
 *   EU   802.15.4g SUN-FSK Mode 1 : Fc = 863.125 MHz + 200 kHz*ch, ch 0..33
 *   China 802.15.4c band centres  : Fc = 780 + 2*ch MHz, ch 0..3
 *                                   (780/782/784/786 MHz, 2 MHz spacing)
 *   US   802.15.4 915 MHz band    : Fc = 906 + 2*ch MHz, ch 0..9
 *                                   (906..924 MHz, 2 MHz spacing;
 *                                    == IEEE 915 MHz channels 1..10) */
static uint32_t prop_freq_khz(uint8_t page, uint8_t channel)
{
    switch (page) {
    case PAGE_779_GFSK: return 780000u + 2000u * (uint32_t)channel;
    case PAGE_915_GFSK: return 906000u + 2000u * (uint32_t)channel;
    case PAGE_900_LRM:  return 906000u + 2000u * (uint32_t)channel; /* SLR on US 915 grid */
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

/* Front-end / synth calibration centre frequency (MHz) for each sub-GHz band.
 * CMD_PROP_RADIO_DIV_SETUP reads .centerFreq when RF_open runs the setup
 * command; it must match the operating band or RX sensitivity/TX matching
 * degrade. loDivider (5) and intFreq are valid across the whole 779..930 MHz
 * band, so only centerFreq needs to track the band.
 *   China 802.15.4c (780..786) -> 783   (band centre)
 *   EU 802.15.4g    (863..870) -> 866   (band centre)
 *   US 915 MHz band (906..924) -> 915   (band centre) */
static uint16_t prop_center_freq_mhz(uint8_t page)
{
    switch (page) {
    case PAGE_779_GFSK: return 783u;
    case PAGE_915_GFSK: return 915u;
    case PAGE_900_LRM:  return 915u;   /* SLR on US 915 grid */
    default:            return 866u;   /* PAGE_868_GFSK */
    }
}

static int prop_setup(uint8_t page)
{
    if (rfHandle != NULL) {
        RF_close(rfHandle);
        rfHandle = NULL;
    }

    /* Calibrate the front-end for this band. Must be set BEFORE RF_open,
     * which executes CMD_PROP_RADIO_DIV_SETUP using this field. */
    RF_cmdPropRadioDivSetup_fsk_200kbps.centerFreq = prop_center_freq_mhz(page);

    RF_Params params;
    RF_Params_init(&params);
    rfHandle = RF_open(&rfObject, &RF_prop_fsk_200kbps,
                       (RF_RadioSetup *)&RF_cmdPropRadioDivSetup_fsk_200kbps,
                       &params);
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    currentMode = &RF_prop_fsk_200kbps;
    currentPage = page;

    uint32_t freq_khz = prop_freq_khz(page, currentChannel);
    RF_cmdFs_fsk_200kbps.frequency = (uint16_t)(freq_khz / 1000u);
    RF_cmdFs_fsk_200kbps.fractFreq = (uint16_t)(((freq_khz % 1000u) * 65536u) / 1000u);
    RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_fsk_200kbps, RF_PriorityNormal, NULL, 0);

    rxq_init();
    RF_cmdPropRxAdv_fsk_200kbps.pQueue = &rxQueue;
    RF_cmdPropRxAdv_fsk_200kbps.rxConf.bAutoFlushIgnored = 0;
    RF_cmdPropRxAdv_fsk_200kbps.rxConf.bAutoFlushCrcErr  = 0;
    RF_cmdPropRxAdv_fsk_200kbps.rxConf.bAppendRssi       = 1;
    RF_cmdPropRxAdv_fsk_200kbps.rxConf.bAppendStatus     = 1;
    return 0;
}

/* ----------------------------------------------------------- PROP SLR (LRM) */

/* SimpleLink Long Range setup. Distinct PHY (RF_prop_lrm) using the
 * non-advanced CMD_PROP_RX/CMD_PROP_TX command pair. Shares the 779-930 MHz
 * sub-GHz front end with the SUN-FSK PHY; centreFreq is retuned per page. */
static int lrm_setup(uint8_t page)
{
    if (rfHandle != NULL) {
        RF_close(rfHandle);
        rfHandle = NULL;
    }

    RF_cmdPropRadioDivSetup_lrm.centerFreq = prop_center_freq_mhz(page);

    RF_Params params;
    RF_Params_init(&params);
    rfHandle = RF_open(&rfObject, &RF_prop_lrm,
                       (RF_RadioSetup *)&RF_cmdPropRadioDivSetup_lrm, &params);
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    currentMode = &RF_prop_lrm;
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
    RF_cmdPropRx_lrm.maxPktLen = BEEHIVE_MAX_FRAME;   /* clamp to RX entry size */
    return 0;
}

/* ----------------------------------------------------------- public API */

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

    reflexJam = false;     /* page change resets reflex state */

    bool was_on = rxOn;
    if (was_on) radio_rx_off();

    GPIO_write(CONFIG_GPIO_RLED, CONFIG_LED_ON);   /* red = radio reconfiguring */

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

    GPIO_write(CONFIG_GPIO_RLED, CONFIG_LED_OFF);  /* reconfigure done */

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

    if (currentPage == PAGE_2400_OQPSK) {
        uint16_t freq = (uint16_t)(2405u + 5u * (channel - 11));
        RF_cmdFs_ieee154.frequency = freq;
        RF_cmdFs_ieee154.fractFreq = 0;
        RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_ieee154,
                  RF_PriorityNormal, NULL, 0);
        RF_cmdIeeeRx_ieee154.channel = channel;
    } else if (currentPage == PAGE_900_LRM) {
        uint32_t freq_khz = prop_freq_khz(currentPage, channel);
        RF_cmdFs_lrm.frequency = (uint16_t)(freq_khz / 1000u);
        RF_cmdFs_lrm.fractFreq =
            (uint16_t)(((freq_khz % 1000u) * 65536u) / 1000u);
        RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_lrm,
                  RF_PriorityNormal, NULL, 0);
    } else {
        uint32_t freq_khz = prop_freq_khz(currentPage, channel);
        RF_cmdFs_fsk_200kbps.frequency = (uint16_t)(freq_khz / 1000u);
        RF_cmdFs_fsk_200kbps.fractFreq =
            (uint16_t)(((freq_khz % 1000u) * 65536u) / 1000u);
        RF_runCmd(rfHandle, (RF_Op *)&RF_cmdFs_fsk_200kbps,
                  RF_PriorityNormal, NULL, 0);
    }
    if (was_on) radio_rx_on();
    return 0;
}

int radio_set_txpower(int8_t dbm)
{
    if (currentPage == PAGE_2400_OQPSK) {
        if (dbm < -20) dbm = -20;
        if (dbm > 5)   dbm = 5;
    } else {
        if (dbm < -20) dbm = -20;
        if (dbm > 20)  dbm = 20;
    }
    txPowerDbm = dbm;
    RF_TxPowerTable_Value pv = RF_TxPowerTable_findValue(
        currentPage == PAGE_2400_OQPSK ? txPowerTable_ieee154 :
        currentPage == PAGE_900_LRM    ? RF_PROP_txPowerTable_lrm :
                                         RF_PROP_txPowerTable_fsk_200kbps,
        dbm);
    if (pv.rawValue == RF_TxPowerTable_INVALID_VALUE)
        return NACK_BAD_PARAM;
    if (rfHandle != NULL) RF_setTxPower(rfHandle, pv);
    return 0;
}

int radio_set_promiscuous(bool on)
{
    promiscuous = on;
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee154.frameFiltOpt.frameFiltEn = on ? 0 : 1;
    }
    return 0;
}

int radio_set_autocrc(bool on)
{
    autoCrc = on;
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee154.rxConfig.bAutoFlushCrc = 0;
        RF_cmdIeeeRx_ieee154.rxConfig.bIncludeCrc   = on ? 0 : 1;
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
    if (rfHandle == NULL) {
        int r = prop_setup(currentPage);
        if (r) return r;
    }
    rxCmdHandle = RF_postCmd(rfHandle, (RF_Op *)&RF_cmdPropRxAdv_fsk_200kbps,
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
        RF_cmdPropTx_lrm.status = 0;
        RF_cmdPropTx_lrm.pktLen = (uint16_t)len;
        RF_cmdPropTx_lrm.pPkt   = (uint8_t *)data;
        (void)append_fcs;
        (void)skip_cca;
        RF_EventMask term = RF_runCmd(rfHandle, (RF_Op *)&RF_cmdPropTx_lrm,
                                      RF_PriorityNormal, NULL, 0);
        return (term & RF_EventLastCmdDone) ? 0 : NACK_RADIO_BUSY;
    }
    if (len > BEEHIVE_MAX_FRAME) return NACK_FRAME_TOO_LONG;
    RF_cmdPropTxAdv_fsk_200kbps.status = 0;
    RF_cmdPropTxAdv_fsk_200kbps.pktLen = (uint16_t)len;
    RF_cmdPropTxAdv_fsk_200kbps.pPkt = (uint8_t *)data;
    (void)append_fcs;
    (void)skip_cca;
    RF_EventMask term = RF_runCmd(rfHandle,
                                  (RF_Op *)&RF_cmdPropTxAdv_fsk_200kbps,
                                  RF_PriorityNormal, NULL, 0);
    return (term & RF_EventLastCmdDone) ? 0 : NACK_RADIO_BUSY;
}

int radio_jam_carrier_on(void)
{
    /* Use the generated CMD_TX_TEST (CW carrier) on the IEEE PHY. */
    if (rfHandle == NULL) return NACK_RADIO_BUSY;
    RF_cmdTxTest_ieee154.config.bUseCw = 1;
    RF_cmdTxTest_ieee154.config.bFsOff = 0;
    RF_cmdTxTest_ieee154.endTrigger.triggerType = TRIG_NEVER;
    rxCmdHandle = RF_postCmd(rfHandle, (RF_Op *)&RF_cmdTxTest_ieee154,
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
    reflexThreshold = threshold;
    reflexJam = true;
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee154.rxConfig.bIncludePhyHdr = 1;
    }
    return 0;
}

int radio_jam_reflex_off(void)
{
    reflexJam = false;
    if (currentPage == PAGE_2400_OQPSK) {
        RF_cmdIeeeRx_ieee154.rxConfig.bIncludePhyHdr = 0;
    }
    return 0;
}

void radio_get_eui64(uint8_t out[8])
{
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
