/*
 * Micro-RTOS inter-device communication bus (ESP-NOW style).
 *
 * COMPILE-TIME OPT-IN: this module is fully compiled out unless the
 * application builds with -DMRTOS_ENABLE_NETBUS=1 (default: disabled).
 *
 * Devices running micro-rtos exchange small CRC-8 protected frames:
 *
 *     [ dst | src | type | seq | len | crc | payload ... ]
 *
 * The application supplies the transport (mrtos_bus_link_t) — UART,
 * SPI, CAN, ESP-NOW, or a TCP/loopback socket in the simulator — and
 * feeds received bytes to mrtos_bus_rx_frame(). Delivery is
 * publish/subscribe by frame type; broadcast (dst=0xFF) reaches every
 * subscribed device. Peer devices are tracked with last-seen tick and
 * can be pruned. All state is static; no heap is used.
 *
 * SPDX-License-Identifier: MIT
 */
#include <string.h>
#include "micro_rtos.h"

#if MRTOS_ENABLE_NETBUS

#define MRTOS_BUS_HEADER 6              /* dst src type seq len crc      */

/* CRC-8 (poly 0x07, no reflection) — cheap error detection for links
 * without their own integrity guarantees. Chains via `init` so the
 * crc byte itself is never covered. */
static uint8_t bus_crc8(const uint8_t *data, size_t len, uint8_t init)
{
    uint8_t crc = init;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (uint8_t)((crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1);
    }
    return crc;
}

static uint8_t frame_crc(const uint8_t *raw, uint8_t plen)
{
    return bus_crc8(&raw[MRTOS_BUS_HEADER], plen,
                    bus_crc8(raw, MRTOS_BUS_HEADER - 1, 0));
}

static mrtos_bus_node_t *peer_slot(mrtos_bus_t *bus, uint8_t node_id)
{
    for (int i = 0; i < MRTOS_BUS_MAX_NODES; i++) {
        if (bus->peers[i].node_id == node_id) return &bus->peers[i];
    }
    /* new peer: take the first free / dead slot */
    for (int i = 0; i < MRTOS_BUS_MAX_NODES; i++) {
        if (!bus->peers[i].alive) {
            memset(&bus->peers[i], 0, sizeof(bus->peers[i]));
            bus->peers[i].node_id = node_id;
            return &bus->peers[i];
        }
    }
    return NULL;                            /* peer table full: drop     */
}

mrtos_err_t mrtos_bus_init(mrtos_bus_t *bus, uint8_t node_id,
                           const mrtos_bus_link_t *link)
{
    MRTOS_CHECK_PARAM(bus);
    if (MRTOS_UNLIKELY(node_id == MRTOS_BUS_BROADCAST || link == NULL ||
                       link->send == NULL))
        return MRTOS_ERR_INVALID_PARAM;
    memset(bus, 0, sizeof(*bus));
    bus->node_id = node_id;
    bus->link    = *link;
    bus->ready   = true;
    return MRTOS_OK;
}

mrtos_err_t mrtos_bus_subscribe(mrtos_bus_t *bus, uint8_t type,
                                mrtos_bus_rx_fn fn, void *user)
{
    MRTOS_CHECK_PARAM(bus);
    if (MRTOS_UNLIKELY(!bus->ready || fn == NULL)) return MRTOS_ERR_NOT_INITIALIZED;
    for (int i = 0; i < MRTOS_BUS_MAX_SUBS; i++) {
        if (bus->subs[i].fn && bus->subs[i].type == type) {
            bus->subs[i].fn   = fn;         /* replace existing sub      */
            bus->subs[i].user = user;
            return MRTOS_OK;
        }
        if (!bus->subs[i].fn) {
            bus->subs[i].fn = fn;
            bus->subs[i].user = user;
            bus->subs[i].type = type;
            return MRTOS_OK;
        }
    }
    return MRTOS_ERR_NO_RESOURCE;           /* subscription slots full   */
}

mrtos_err_t mrtos_bus_unsubscribe(mrtos_bus_t *bus, uint8_t type)
{
    MRTOS_CHECK_PARAM(bus);
    if (MRTOS_UNLIKELY(!bus->ready)) return MRTOS_ERR_NOT_INITIALIZED;
    for (int i = 0; i < MRTOS_BUS_MAX_SUBS; i++) {
        if (bus->subs[i].fn && bus->subs[i].type == type) {
            bus->subs[i].fn = NULL;
            bus->subs[i].user = NULL;
            bus->subs[i].type = 0;
            return MRTOS_OK;
        }
    }
    return MRTOS_ERR_GENERIC;
}

mrtos_err_t mrtos_bus_send(mrtos_bus_t *bus, uint8_t dst, uint8_t type,
                           const void *payload, uint8_t len)
{
    MRTOS_CHECK_PARAM(bus);
    if (MRTOS_UNLIKELY(!bus->ready || dst == 0)) return MRTOS_ERR_NOT_INITIALIZED;
    if (MRTOS_UNLIKELY(len > MRTOS_BUS_MAX_PAYLOAD)) return MRTOS_ERR_INVALID_PARAM;

    uint8_t raw[MRTOS_BUS_MAX_FRAME];
    raw[0] = dst;
    raw[1] = bus->node_id;
    raw[2] = type;
    raw[3] = ++bus->seq;                    /* wraps at 255, by design   */
    raw[4] = len;
    raw[5] = 0;                             /* crc placeholder           */
    if (len) memcpy(&raw[MRTOS_BUS_HEADER], payload, len);
    raw[5] = frame_crc(raw, len);

    mrtos_err_t err = bus->link.send(raw, (size_t)MRTOS_BUS_HEADER + len,
                                     bus->link.ctx);
    if (err == MRTOS_OK) bus->tx_frames++; else bus->rx_drops++;
    return err;
}

mrtos_err_t mrtos_bus_rx_frame(mrtos_bus_t *bus, const uint8_t *raw, size_t len)
{
    MRTOS_CHECK_PARAM(bus);
    if (MRTOS_UNLIKELY(!bus->ready)) return MRTOS_ERR_NOT_INITIALIZED;
    if (MRTOS_UNLIKELY(len < MRTOS_BUS_HEADER || len > (size_t)MRTOS_BUS_MAX_FRAME))
        { bus->rx_drops++; return MRTOS_ERR_INVALID_PARAM; }

    uint8_t plen = raw[4];
    if ((size_t)plen + MRTOS_BUS_HEADER != len)
        { bus->rx_drops++; return MRTOS_ERR_INVALID_PARAM; }

    uint8_t want = frame_crc(raw, plen);
    if (want != raw[5]) { bus->crc_errors++; return MRTOS_ERR_GENERIC; }

    uint8_t dst = raw[0];
    if (dst != bus->node_id && dst != MRTOS_BUS_BROADCAST)
        return MRTOS_OK;                    /* not for us: silently pass */

    mrtos_bus_frame_t frm;
    frm.dst  = dst;
    frm.src  = raw[1];
    frm.type = raw[2];
    frm.seq  = raw[3];
    frm.len  = plen;
    frm.crc  = raw[5];
    if (plen) memcpy(frm.payload, &raw[MRTOS_BUS_HEADER], plen);

    /* peer tracking */
    if (frm.src != bus->node_id) {
        mrtos_bus_node_t *p = peer_slot(bus, frm.src);
        if (p) {
            p->last_seen = mrtos_tick_count();
            p->alive = true;
            p->name = NULL;
        }
    }

    /* dispatch to subscribers of this type */
    bool delivered = false;
    for (int i = 0; i < MRTOS_BUS_MAX_SUBS; i++) {
        if (bus->subs[i].fn && bus->subs[i].type == frm.type) {
            bus->subs[i].fn(&frm, bus->subs[i].user);
            delivered = true;
        }
    }
    if (delivered) { bus->rx_frames++; return MRTOS_OK; }
    bus->rx_drops++;
    return MRTOS_ERR_NO_RESOURCE;           /* no subscriber for type    */
}

mrtos_bus_node_t *mrtos_bus_peer(mrtos_bus_t *bus, uint8_t node_id)
{
    if (MRTOS_UNLIKELY(bus == NULL || !bus->ready)) return NULL;
    for (int i = 0; i < MRTOS_BUS_MAX_NODES; i++)
        if (bus->peers[i].alive && bus->peers[i].node_id == node_id)
            return &bus->peers[i];
    return NULL;
}

/* Mark peers that have not been heard from as gone. */
uint32_t mrtos_bus_prune_peers(mrtos_bus_t *bus, uint32_t timeout_ticks)
{
    if (MRTOS_UNLIKELY(bus == NULL || !bus->ready)) return 0;
    uint32_t now = mrtos_tick_count(), pruned = 0;
    for (int i = 0; i < MRTOS_BUS_MAX_NODES; i++) {
        mrtos_bus_node_t *p = &bus->peers[i];
        if (p->alive && (uint32_t)(now - p->last_seen) > timeout_ticks) {
            p->alive = false;
            pruned++;
        }
    }
    return pruned;
}

void mrtos_bus_dump(mrtos_bus_t *bus)
{
    if (MRTOS_UNLIKELY(bus == NULL || !bus->ready)) return;
    uint32_t cs = mrtos_enter_critical();
    mrtos_dbg_print("== mrtos bus node %u ==\n", (unsigned)bus->node_id);
    mrtos_dbg_print("  tx=%u rx=%u drops=%u crc_errors=%u\n",
                    (unsigned)bus->tx_frames, (unsigned)bus->rx_frames,
                    (unsigned)bus->rx_drops, (unsigned)bus->crc_errors);
    int n = 0;
    for (int i = 0; i < MRTOS_BUS_MAX_NODES; i++) {
        if (!bus->peers[i].alive) continue;
        mrtos_dbg_print("  peer %u last_seen=%u\n",
                        (unsigned)bus->peers[i].node_id,
                        (unsigned)bus->peers[i].last_seen);
        n++;
    }
    mrtos_dbg_print("  %d peer(s) alive\n", n);
    mrtos_exit_critical(cs);
}

#else /* !MRTOS_ENABLE_NETBUS: feature disabled — stubs only */

mrtos_err_t mrtos_bus_init(mrtos_bus_t *bus, uint8_t node_id,
                           const mrtos_bus_link_t *link)
{ (void)bus; (void)node_id; (void)link; return MRTOS_ERR_NOT_INITIALIZED; }
mrtos_err_t mrtos_bus_subscribe(mrtos_bus_t *bus, uint8_t type,
                                mrtos_bus_rx_fn fn, void *user)
{ (void)bus; (void)type; (void)fn; (void)user; return MRTOS_ERR_NOT_INITIALIZED; }

#endif /* MRTOS_ENABLE_NETBUS */
