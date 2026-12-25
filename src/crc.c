/*
 * Micro-RTOS CRC utilities: tiny checksum helpers for sensor payloads,
 * configuration blocks and bus frames.
 *
 *   - mrtos_crc8()  : CRC-8, poly 0x07, MSB-first, init 0x00 — the same
 *                     CRC the netbus frames use; check("123456789") =
 *                     0xF4.
 *   - mrtos_crc16() : CRC-16/CCITT-FALSE, poly 0x1021, init 0xFFFF;
 *                     check("123456789") = 0x29B1.
 *
 * Bit-at-a-time implementations: zero tables, zero heap, a handful of
 * code bytes — suitable for every profile including TINY.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdint.h>
#include <stddef.h>
#include "micro_rtos.h"

uint8_t mrtos_crc8(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint8_t crc = 0;
    while (len--) {
        crc ^= *p++;
        for (int b = 0; b < 8; b++)
            crc = (uint8_t)((crc & 0x80) ? (crc << 1) ^ 0x07 : (crc << 1));
    }
    return crc;
}

uint16_t mrtos_crc16(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint16_t crc = 0xFFFF;
    while (len--) {
        crc ^= (uint16_t)((uint16_t)(*p++) << 8);
        for (int b = 0; b < 8; b++)
            crc = (uint16_t)((crc & 0x8000) ? (crc << 1) ^ 0x1021 : (crc << 1));
    }
    return crc;
}
