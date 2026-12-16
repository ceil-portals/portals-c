// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for Zephyr's <zephyr/bluetooth/uuid.h>, for the tests on a development machine: it is not Zephyr.
#ifndef STANDIN_UUID_H
#define STANDIN_UUID_H

#include <stdint.h>

enum { BT_UUID_TYPE_16 = 0, BT_UUID_TYPE_128 = 2 };

struct bt_uuid {
  uint8_t type;
};
struct bt_uuid_16 {
  struct bt_uuid uuid;
  uint16_t val;
};
struct bt_uuid_128 {
  struct bt_uuid uuid;
  uint8_t val[16];
};

#define BT_UUID_INIT_16(value) { .uuid = { BT_UUID_TYPE_16 }, .val = (value) }
#define BT_UUID_INIT_128(...) { .uuid = { BT_UUID_TYPE_128 }, .val = { __VA_ARGS__ } }
#define BT_UUID_DECLARE_16(value) ((const struct bt_uuid *)((const struct bt_uuid_16[]){ BT_UUID_INIT_16(value) }))
#define BT_UUID_DECLARE_128(...) ((const struct bt_uuid *)((const struct bt_uuid_128[]){ BT_UUID_INIT_128(__VA_ARGS__) }))

#define BT_UUID_GATT_PRIMARY BT_UUID_DECLARE_16(0x2800)
#define BT_UUID_GATT_CHRC BT_UUID_DECLARE_16(0x2803)
#define BT_UUID_GATT_CCC BT_UUID_DECLARE_16(0x2902)

#endif
