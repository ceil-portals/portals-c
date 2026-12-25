// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The Bluetooth LE ether on Zephyr: the stack under ether-ble.h on Zephyr's own Bluetooth, for a device that
// visitors connect to, the service that ether-ble.h specifies, and the table of the core on this ether.
#ifndef ETHER_BLE_ZEPHYR_H
#define ETHER_BLE_ZEPHYR_H

#include "ether-ble.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ETHER_BLE_MAX_WAITING
#define ETHER_BLE_MAX_WAITING 8 // packets that wait for the core's thread
#endif

// The application's Bluetooth LE ether, to plug into its core.
ether *ether_ble_zephyr(void);

// The complete table for the one core on this ether, from the `allow` that the application provides:
//   static const portal_api api = ETHER_BLE_ZEPHYR_API(portal_anyone);
// With NULL for `allow`, every visitor is denied. It is ETHER_API with the three members below, so a connection
// begins only with random numbers from bt_rand, Bluetooth's own random source.
#define ETHER_BLE_ZEPHYR_API(allow_)                                                                                         \
  { ETHER_MEMBERS, .allow = (allow_), .random = ether_ble_zephyr_drawn, PORTAL_CBOR, .expose = portal_op_expose,             \
    .unexpose = portal_op_unexpose, .receive = portal_op_receive, .open = ether_ble_zephyr_open, .call = portal_op_call,     \
    .reply = portal_op_reply, .close = portal_op_close, .flush = portal_op_flush, .repeat = portal_op_repeat,                \
    .begin = ether_ble_zephyr_begin, .end = portal_op_end, .push = portal_op_push, .decide = portal_op_decide,               \
    .start = portal_op_start, .take = portal_op_take, .confirm = portal_op_confirm, .say = portal_op_say, .over = portal_op_over }

// The table's `begin` and `open`. Each draws the random numbers that the core's own member uses, and then calls
// that member. If bt_rand fails, `begin` returns NULL and `open` returns 0, as when no slot is free.
portal_connection *ether_ble_zephyr_begin(portal_bytes name, bool hosted, uint32_t link, uint32_t who, portals_core *core);
uint32_t ether_ble_zephyr_open(const char *name, uint32_t link, portals_core *core);
// The table's `random`: returns the next number that one of the two drew. It works only together with them: if no
// drawn number is left, it calls k_panic and never returns.
uint32_t ether_ble_zephyr_drawn(void);

#ifdef __cplusplus
}
#endif

#endif
