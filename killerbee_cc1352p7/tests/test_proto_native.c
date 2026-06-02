/*
 * test_proto_native.c -- compiles proto.c in a host-side test harness so
 * we can independently confirm the firmware codec produces the same bytes
 * the Python driver expects.
 *
 * Build & run:
 *     gcc -I../firmware/cc1352p7_beehive/src \
 *         -o /tmp/test_proto_native \
 *         test_proto_native.c \
 *         ../firmware/cc1352p7_beehive/src/proto.c
 *     /tmp/test_proto_native
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>

#include "proto.h"

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

/* ---------------------- CRC vector ---------------------- */
static void test_crc(void)
{
    /* The classic test vector for CRC-16/CCITT-FALSE (poly 0x1021,
       init 0xFFFF, no reflect) over "123456789" is 0x29B1. */
    CHECK(beehive_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
    CHECK(beehive_crc16(NULL, 0) == 0xFFFF);

    /* Same payload as Python test: cmd=0x01 (PING), len=0, body checks.
     * Confirmed by running the Python implementation on the same input. */
    uint8_t body[] = {0x01, 0x00};
    uint16_t c = beehive_crc16(body, sizeof(body));
    CHECK(c == 0x2E3E);
}

/* ---------------------- pack -> roundtrip ---------------------- */
static uint8_t last_cmd;
static size_t  last_len;
static uint8_t last_payload[256];

static void cb(uint8_t cmd, const uint8_t *p, size_t n)
{
    last_cmd = cmd;
    last_len = n;
    if (n) memcpy(last_payload, p, n);
}

static void test_pack_roundtrip(void)
{
    /* Build PING with payload */
    uint8_t out[MAX_WIRE_FRAME];
    uint8_t payload[] = {0x7E, 0x7D, 0x55, 0x7E};
    size_t n = beehive_pack(0xAB, payload, sizeof(payload), out, sizeof(out));
    CHECK(n > 0);
    /* Must begin and end with FRAME_DELIM */
    CHECK(out[0]     == FRAME_DELIM);
    CHECK(out[n - 1] == FRAME_DELIM);
    /* No FRAME_DELIM bytes inside */
    for (size_t i = 1; i < n - 1; i++) {
        CHECK(out[i] != FRAME_DELIM);
    }
    /* Feed back into decoder */
    beehive_decoder_t d;
    beehive_decoder_init(&d, cb);
    last_cmd = 0; last_len = 0;
    for (size_t i = 0; i < n; i++) beehive_decoder_feed(&d, out[i]);
    CHECK(last_cmd == 0xAB);
    CHECK(last_len == sizeof(payload));
    CHECK(memcmp(last_payload, payload, last_len) == 0);
}

/* ---------------------- byte-for-byte vs Python ---------------------- */
/* Python: _build_frame(CMD_PING) yields
 *   pre-escape body = [0x01, 0x00, crcL, crcH] with CRC = 0x2E3E
 *     -> [0x01, 0x00, 0x3E, 0x2E]
 *   no bytes need escaping, so wire = 0x7E 0x01 0x00 0x3E 0x2E 0x7E
 * Verified by running the Python driver on the same input.
 */
static void test_against_python_vector(void)
{
    static const uint8_t expected[] = {0x7E, 0x01, 0x00, 0x3E, 0x2E, 0x7E};
    uint8_t out[MAX_WIRE_FRAME];
    size_t n = beehive_pack(0x01 /* CMD_PING */, NULL, 0, out, sizeof(out));
    CHECK(n == sizeof(expected));
    CHECK(memcmp(out, expected, n) == 0);
    if (memcmp(out, expected, n) != 0) {
        fprintf(stderr, "  expected: ");
        for (size_t i = 0; i < sizeof(expected); i++) fprintf(stderr, "%02x ", expected[i]);
        fprintf(stderr, "\n  got:      ");
        for (size_t i = 0; i < n; i++) fprintf(stderr, "%02x ", out[i]);
        fprintf(stderr, "\n");
    }
}

/* ---------------------- escape both bytes ---------------------- */
static void test_escape(void)
{
    uint8_t p[] = {0x7E};
    uint8_t out[MAX_WIRE_FRAME];
    size_t n = beehive_pack(0x10, p, 1, out, sizeof(out));
    /* Pre-escape body: 0x10 0x01 0x7E crcL crcH
     * CRC of [0x10, 0x01, 0x7E] under CCITT-FALSE: must match the wire. */
    /* Just check structural invariants */
    CHECK(n > 0);
    CHECK(out[0] == FRAME_DELIM);
    CHECK(out[n - 1] == FRAME_DELIM);
    /* The data byte 0x7E must appear escaped as 0x7D 0x5E somewhere */
    int found = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        if (out[i] == 0x7D && out[i + 1] == 0x5E) { found = 1; break; }
    }
    CHECK(found);
}

/* ---------------------- garbage tolerance ---------------------- */
static void test_garbage_then_valid(void)
{
    uint8_t out[MAX_WIRE_FRAME];
    size_t n = beehive_pack(0x42, (const uint8_t *)"abc", 3, out, sizeof(out));
    beehive_decoder_t d;
    beehive_decoder_init(&d, cb);
    last_cmd = 0; last_len = 0;
    /* Push junk first */
    uint8_t junk[] = {0x00, 0xAA, 0xBB, 0x7D};
    for (size_t i = 0; i < sizeof(junk); i++) beehive_decoder_feed(&d, junk[i]);
    for (size_t i = 0; i < n; i++) beehive_decoder_feed(&d, out[i]);
    CHECK(last_cmd == 0x42);
    CHECK(last_len == 3);
    CHECK(memcmp(last_payload, "abc", 3) == 0);
}

/* ---------------------- bad CRC dropped ---------------------- */
static void test_bad_crc_dropped(void)
{
    uint8_t out[MAX_WIRE_FRAME];
    size_t n = beehive_pack(0x42, (const uint8_t *)"abc", 3, out, sizeof(out));
    /* Corrupt one byte right before the trailing delimiter */
    out[n - 2] ^= 0xFF;
    beehive_decoder_t d;
    beehive_decoder_init(&d, cb);
    last_cmd = 0xFF;
    for (size_t i = 0; i < n; i++) beehive_decoder_feed(&d, out[i]);
    CHECK(last_cmd == 0xFF);  /* unchanged -- callback NOT called */
}

int main(void)
{
    test_crc();
    test_pack_roundtrip();
    test_against_python_vector();
    test_escape();
    test_garbage_then_valid();
    test_bad_crc_dropped();

    if (failures == 0) {
        printf("All firmware-codec tests passed.\n");
        return 0;
    }
    printf("%d failure(s).\n", failures);
    return 1;
}
