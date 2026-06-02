/*
 * main.c -- Beehive firmware main loop for LP-CC1352P7-1.
 *
 * Responsibilities:
 *   - Initialize the UART (XDS110 application port -> /dev/ttyACM0)
 *   - Initialize the radio
 *   - Decode commands from the host
 *   - Pack received RF frames into wire frames for the host
 *
 * Threading model: FreeRTOS or TI-RTOS 7. This file is RTOS-agnostic; it
 * uses two tasks and a small ring buffer to decouple the UART RX callback
 * from command processing, and the RF Driver callback from UART TX.
 */

#include "proto.h"
#include "radio.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <ti/drivers/UART2.h>
#include <ti/drivers/GPIO.h>
#include "ti_drivers_config.h"

#include <FreeRTOS.h>
#include <task.h>
#include <queue.h>
#include <semphr.h>

/* ----------------------------------------------------- static state */

static UART2_Handle uartHandle;
static beehive_decoder_t dec;

/* Outbound queue: holds raw wire frames (already escaped) for the UART TX
 * task to send. Bounded length to avoid runaway RX flooding the host. */
#define TX_QUEUE_DEPTH    16

typedef struct {
    uint16_t len;
    uint8_t  data[MAX_WIRE_FRAME];
} txframe_t;

static QueueHandle_t txQueue;
static SemaphoreHandle_t cmdMutex;   /* serializes command dispatch */

/* ----------------------------------------------------- TX path */

static void send_packed(const uint8_t *buf, size_t len)
{
    txframe_t f;
    if (len > sizeof(f.data)) return;
    f.len = (uint16_t)len;
    memcpy(f.data, buf, len);
    /* Drop on overflow rather than block (we'd rather lose an RX frame
     * than stall the radio). */
    xQueueSend(txQueue, &f, 0);
}

static void send_event(uint8_t evt, const uint8_t *payload, size_t len)
{
    uint8_t buf[MAX_WIRE_FRAME];
    size_t n = beehive_pack(evt, payload, len, buf, sizeof(buf));
    if (n) send_packed(buf, n);
}

static void send_ack(uint8_t cmd)
{
    send_event(EVT_ACK, &cmd, 1);
}

static void send_nack(uint8_t cmd, uint8_t code)
{
    uint8_t p[2] = {cmd, code};
    send_event(EVT_NACK, p, 2);
}

static void send_info(uint8_t evt /* EVT_INFO or EVT_BOOT */)
{
    uint8_t p[8 /*tag+null*/ + 2 /*ver*/ + 4 /*build*/ + 8 /*eui*/];
    memcpy(p, "BEEHIVE", 7);
    p[7] = 0;
    p[8] = BEEHIVE_FW_MAJOR;
    p[9] = BEEHIVE_FW_MINOR;
    uint32_t build = BEEHIVE_FW_BUILD;
    p[10] = (uint8_t)(build & 0xFF);
    p[11] = (uint8_t)((build >> 8) & 0xFF);
    p[12] = (uint8_t)((build >> 16) & 0xFF);
    p[13] = (uint8_t)((build >> 24) & 0xFF);
    radio_get_eui64(&p[14]);
    send_event(evt, p, sizeof(p));
}

/* ----------------------------------------------------- RX from radio */

static void on_radio_rx(uint8_t channel, uint8_t page, int16_t rssi,
                        uint8_t lqi, bool valid_fcs, bool fcs_stripped,
                        uint32_t rat_ts, const uint8_t *data, size_t len)
{
    /* Build EVT_RX_FRAME payload */
    if (len > MAX_PAYLOAD - 10) len = MAX_PAYLOAD - 10;
    uint8_t payload[MAX_PAYLOAD];
    payload[0] = channel;
    payload[1] = page;
    payload[2] = (uint8_t)(rssi & 0xFF);
    payload[3] = (uint8_t)((rssi >> 8) & 0xFF);
    payload[4] = lqi;
    uint8_t flags = 0;
    if (valid_fcs)    flags |= RX_FLAG_VALID_FCS;
    if (fcs_stripped) flags |= RX_FLAG_FCS_STRIPPED;
    payload[5] = flags;
    payload[6] = (uint8_t)(rat_ts & 0xFF);
    payload[7] = (uint8_t)((rat_ts >> 8) & 0xFF);
    payload[8] = (uint8_t)((rat_ts >> 16) & 0xFF);
    payload[9] = (uint8_t)((rat_ts >> 24) & 0xFF);
    memcpy(&payload[10], data, len);
    send_event(EVT_RX_FRAME, payload, 10 + len);
}

/* ----------------------------------------------------- command dispatch */

static void handle_cmd(uint8_t cmd, const uint8_t *p, size_t len)
{
    xSemaphoreTake(cmdMutex, portMAX_DELAY);
    switch (cmd) {
    case CMD_PING:
        send_event(EVT_PONG, NULL, 0);
        break;

    case CMD_GET_INFO:
        send_info(EVT_INFO);
        break;

    case CMD_RESET:
        send_ack(cmd);
        /* Give UART a moment to drain, then NVIC reset. */
        vTaskDelay(pdMS_TO_TICKS(20));
        NVIC_SystemReset();
        break;

    case CMD_SET_CHANNEL:
        if (len != 1) { send_nack(cmd, NACK_BAD_PARAM); break; }
        {
            int r = radio_set_channel(p[0]);
            if (r) send_nack(cmd, (uint8_t)r);
            else   send_ack(cmd);
        }
        break;

    case CMD_SET_PAGE:
        if (len != 1) { send_nack(cmd, NACK_BAD_PARAM); break; }
        {
            int r = radio_set_page(p[0]);
            if (r) send_nack(cmd, (uint8_t)r);
            else   send_ack(cmd);
        }
        break;

    case CMD_SET_TXPOWER:
        if (len != 1) { send_nack(cmd, NACK_BAD_PARAM); break; }
        {
            int r = radio_set_txpower((int8_t)p[0]);
            if (r) send_nack(cmd, (uint8_t)r);
            else   send_ack(cmd);
        }
        break;

    case CMD_SNIFF_START: {
        int r = radio_rx_on();
        if (r) send_nack(cmd, (uint8_t)r);
        else   send_ack(cmd);
        break;
    }
    case CMD_SNIFF_STOP: {
        int r = radio_rx_off();
        if (r) send_nack(cmd, (uint8_t)r);
        else   send_ack(cmd);
        break;
    }

    case CMD_TX_FRAME:
        if (len < 1 + 1) { send_nack(cmd, NACK_BAD_PARAM); break; }
        {
            uint8_t flags = p[0];
            const uint8_t *frame = &p[1];
            size_t fl = len - 1;
            int r = radio_tx_frame(frame, fl,
                                   (flags & TX_FLAG_APPEND_FCS) != 0,
                                   (flags & TX_FLAG_SKIP_CCA)    != 0);
            if (r) {
                send_nack(cmd, (uint8_t)r);
            } else {
                send_ack(cmd);
                uint8_t st = 0;
                send_event(EVT_TX_DONE, &st, 1);
            }
        }
        break;

    case CMD_JAM_CARRIER_ON: {
        int r = radio_jam_carrier_on();
        if (r) send_nack(cmd, (uint8_t)r);
        else   send_ack(cmd);
        break;
    }
    case CMD_JAM_CARRIER_OFF: {
        int r = radio_jam_carrier_off();
        if (r) send_nack(cmd, (uint8_t)r);
        else   send_ack(cmd);
        break;
    }
    case CMD_JAM_REFLEX_ON:
        if (len != 1) { send_nack(cmd, NACK_BAD_PARAM); break; }
        {
            int r = radio_jam_reflex_on(p[0]);
            if (r) send_nack(cmd, (uint8_t)r);
            else   send_ack(cmd);
        }
        break;
    case CMD_JAM_REFLEX_OFF: {
        int r = radio_jam_reflex_off();
        if (r) send_nack(cmd, (uint8_t)r);
        else   send_ack(cmd);
        break;
    }

    case CMD_SET_PROMISC:
        if (len != 1) { send_nack(cmd, NACK_BAD_PARAM); break; }
        radio_set_promiscuous(p[0] != 0);
        send_ack(cmd);
        break;

    case CMD_SET_AUTOCRC:
        if (len != 1) { send_nack(cmd, NACK_BAD_PARAM); break; }
        radio_set_autocrc(p[0] != 0);
        send_ack(cmd);
        break;

    default:
        send_nack(cmd, NACK_UNKNOWN_CMD);
        break;
    }
    xSemaphoreGive(cmdMutex);
}

/* ----------------------------------------------------- UART tasks */

static void uart_tx_task(void *arg)
{
    (void)arg;
    txframe_t f;
    while (1) {
        if (xQueueReceive(txQueue, &f, portMAX_DELAY) == pdTRUE) {
            size_t written = 0;
            UART2_write(uartHandle, f.data, f.len, &written);
        }
    }
}

static void uart_rx_task(void *arg)
{
    (void)arg;
    uint8_t buf[64];
    size_t n;
    while (1) {
        if (UART2_read(uartHandle, buf, sizeof(buf), &n) == UART2_STATUS_SUCCESS) {
            for (size_t i = 0; i < n; i++) {
                beehive_decoder_feed(&dec, buf[i]);
            }
        }
    }
}

/* ----------------------------------------------------- init */

static void on_frame_cb(uint8_t cmd, const uint8_t *payload, size_t len)
{
    handle_cmd(cmd, payload, len);
}

int main_app(void)
{
    /* Driver init done by GPIO_init/UART2_init in ti_drivers_config.c. */
    GPIO_init();

    UART2_Params up;
    UART2_Params_init(&up);
    up.baudRate   = 115200;
    up.readMode   = UART2_Mode_BLOCKING;
    up.writeMode  = UART2_Mode_BLOCKING;
    up.readReturnMode = UART2_ReadReturnMode_PARTIAL;
    uartHandle = UART2_open(CONFIG_UART2_0, &up);
    if (uartHandle == NULL) {
        while (1) ;     /* fatal */
    }

    beehive_decoder_init(&dec, on_frame_cb);
    cmdMutex = xSemaphoreCreateMutex();
    txQueue  = xQueueCreate(TX_QUEUE_DEPTH, sizeof(txframe_t));

    if (radio_init(on_radio_rx) != 0) {
        /* Radio failed: still continue so PING works for diagnosis. */
    }

    xTaskCreate(uart_tx_task, "uart_tx", 1024, NULL, 3, NULL);
    xTaskCreate(uart_rx_task, "uart_rx", 1024, NULL, 3, NULL);

    /* Announce ourselves once. */
    send_info(EVT_BOOT);

    vTaskStartScheduler();
    while (1) ;
}
