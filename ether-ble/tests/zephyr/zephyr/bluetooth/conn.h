// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A stub for Zephyr's <zephyr/bluetooth/conn.h>, for the tests on a development machine: it is not Zephyr.
#ifndef STANDIN_CONN_H
#define STANDIN_CONN_H

#include <stdint.h>

struct bt_conn; // the stack's own

enum bt_conn_type { BT_CONN_TYPE_LE = 1 };

uint8_t bt_conn_index(const struct bt_conn *conn);
void bt_conn_foreach(enum bt_conn_type type, void (*func)(struct bt_conn *conn, void *data), void *data);
struct bt_conn *bt_conn_ref(struct bt_conn *conn);
void bt_conn_unref(struct bt_conn *conn);

struct bt_conn_cb {
  void (*connected)(struct bt_conn *conn, uint8_t err);
  void (*disconnected)(struct bt_conn *conn, uint8_t reason);
};
// Zephyr collects every set of callbacks registered this way. Here there is space for one, and the tests call it.
#define BT_CONN_CB_DEFINE(_name) const struct bt_conn_cb standin_conn_cb

// For the tests: a connection begins and ends as it would in Zephyr, and the references taken and not released.
extern const struct bt_conn_cb standin_conn_cb;
struct bt_conn *standin_connect(uint8_t index, uint16_t mtu);
void standin_disconnect(struct bt_conn *conn);
extern int standin_refs;

#endif
