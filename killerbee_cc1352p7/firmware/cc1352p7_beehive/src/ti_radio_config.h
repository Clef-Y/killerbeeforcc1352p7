/*
 *  ======== ti_radio_config.h ========
 *  Configured RadioConfig module definitions
 *
 *  DO NOT EDIT - This file is generated for the CC1352P7RGZ
 *  by the SysConfig tool.
 *
 *  Radio Config module version : 1.20.0
 *  SmartRF Studio data version : 2.32.0
 */
#ifndef _TI_RADIO_CONFIG_H_
#define _TI_RADIO_CONFIG_H_

#include <ti/devices/DeviceFamily.h>
#include DeviceFamily_constructPath(driverlib/rf_mailbox.h)
#include DeviceFamily_constructPath(driverlib/rf_common_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_ieee_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_prop_cmd.h)
#include <ti/drivers/rf/RF.h>

/* SmartRF Studio version that the RF data is fetched from */
#define SMARTRF_STUDIO_VERSION "2.32.0"

// *********************************************************************************
//   RF Frontend configuration
// *********************************************************************************
// RF design based on: LP_CC1352P7-1
#define LP_CC1352P7_1

// High-Power Amplifier supported
#define SUPPORT_HIGH_PA

// RF frontend configuration
#define FRONTEND_SUB1G_DIFF_RF
#define FRONTEND_SUB1G_EXT_BIAS
#define FRONTEND_24G_DIFF_RF
#define FRONTEND_24G_EXT_BIAS

// Supported frequency bands
#define SUPPORT_FREQBAND_868
#define SUPPORT_FREQBAND_2400

// TX power table size definitions
#define TXPOWERTABLE_868_PA13_SIZE 20 // 868 MHz, 13 dBm
#define TXPOWERTABLE_868_PA20_SIZE 8 // 868 MHz, 20 dBm
#define TXPOWERTABLE_868_PA13_20_SIZE 25 // 868 MHz, 13 + 20 dBm
#define TXPOWERTABLE_2400_PA5_SIZE 16 // 2400 MHz, 5 dBm

// TX power tables
extern RF_TxPowerTable_Entry txPowerTable_868_pa13[]; // 868 MHz, 13 dBm
extern RF_TxPowerTable_Entry txPowerTable_868_pa20[]; // 868 MHz, 20 dBm
extern RF_TxPowerTable_Entry txPowerTable_868_pa13_20[]; // 868 MHz, 13 + 20 dBm
extern RF_TxPowerTable_Entry txPowerTable_2400_pa5[]; // 2400 MHz, 5 dBm



//*********************************************************************************
//  RF Setting:   IEEE 802.15.4-2006, 250 kbps, OQPSK, DSSS = 1:8
//
//  PHY:          ieee154
//  Setting file: setting_ieee_802_15_4.json
//*********************************************************************************

// PA table usage
#define TX_POWER_TABLE_SIZE_ieee154 TXPOWERTABLE_2400_PA5_SIZE

#define txPowerTable_ieee154 txPowerTable_2400_pa5

// TI-RTOS RF Mode object
extern RF_Mode RF_prop_ieee154;

// RF Core API commands
extern rfc_CMD_RADIO_SETUP_PA_t RF_cmdRadioSetup_ieee154;
extern rfc_CMD_FS_t RF_cmdFs_ieee154;
extern rfc_CMD_IEEE_TX_t RF_cmdIeeeTx_ieee154;
extern rfc_CMD_IEEE_RX_t RF_cmdIeeeRx_ieee154;
extern rfc_CMD_TX_TEST_t RF_cmdTxTest_ieee154;

// RF Core API overrides
extern uint32_t pOverrides_ieee154[];


//*********************************************************************************
//  RF Setting:   200 kbps, 50 kHz Deviation, 2-GFSK, 311 kHz RX Bandwidth
//
//  PHY:          2gfsk200kbps154g
//  Setting file: setting_tc746_154g.json
//*********************************************************************************

// PA table usage
#define RF_PROP_TX_POWER_TABLE_SIZE_fsk_200kbps TXPOWERTABLE_868_PA13_20_SIZE

#define RF_PROP_txPowerTable_fsk_200kbps txPowerTable_868_pa13_20

// TI-RTOS RF Mode object
extern RF_Mode RF_prop_fsk_200kbps;

// RF Core API commands
extern rfc_CMD_PROP_RADIO_DIV_SETUP_PA_t RF_cmdPropRadioDivSetup_fsk_200kbps;
extern rfc_CMD_FS_t RF_cmdFs_fsk_200kbps;
extern rfc_CMD_PROP_TX_ADV_t RF_cmdPropTxAdv_fsk_200kbps;
extern rfc_CMD_PROP_RX_ADV_t RF_cmdPropRxAdv_fsk_200kbps;

// RF Core API overrides
extern uint32_t pOverrides_fsk_200kbps[];
extern uint32_t pOverrides_fsk_200kbpsTxStd[];
extern uint32_t pOverrides_fsk_200kbpsTx20[];

//*********************************************************************************
//  RF Setting:   SimpleLink Long Range, 2.5 kbps (20 ksps), 5 kHz Deviation, 2-GFSK, 34 kHz RX Bandwidth, FEC = 1:2, DSSS = 1:4
//
//  PHY:          slr2500bps2gfsk
//  Setting file: setting_tc881.json
//*********************************************************************************

// PA table usage
#define RF_PROP_TX_POWER_TABLE_SIZE_lrm TXPOWERTABLE_868_PA13_20_SIZE

#define RF_PROP_txPowerTable_lrm txPowerTable_868_pa13_20

// TI-RTOS RF Mode object
extern RF_Mode RF_prop_lrm;

// RF Core API commands
extern rfc_CMD_PROP_RADIO_DIV_SETUP_PA_t RF_cmdPropRadioDivSetup_lrm;
extern rfc_CMD_FS_t RF_cmdFs_lrm;
extern rfc_CMD_PROP_TX_t RF_cmdPropTx_lrm;
extern rfc_CMD_PROP_RX_t RF_cmdPropRx_lrm;

// RF Core API overrides
extern uint32_t pOverrides_lrm[];
extern uint32_t pOverrides_lrmTxStd[];
extern uint32_t pOverrides_lrmTx20[];

#endif // _TI_RADIO_CONFIG_H_
