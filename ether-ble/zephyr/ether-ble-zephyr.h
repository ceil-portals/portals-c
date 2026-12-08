// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The Bluetooth LE ether on Zephyr: the stack under ether-ble.h on Zephyr's own Bluetooth, for a device that
// visitors connect to, and the service that ether-ble.h specifies.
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
// For the core's table: 32 bits from Bluetooth's own random source, or the cycle count if that fails.
uint32_t ether_ble_zephyr_random(void);

#ifdef __cplusplus
}
#endif

#endif
