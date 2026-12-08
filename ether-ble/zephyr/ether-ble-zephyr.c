// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The Bluetooth LE ether on Zephyr: the stack under ether-ble.h. Bluetooth's own thread only queues what
// arrives: a packet a visitor wrote, or the end of a connection. The core's thread takes them one at a time in
// `receive`, and its frames are sent as notifications. A link is a connection's index plus one.
#include "ether-ble-zephyr.h"
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/crypto.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>

// An item that arrived from Bluetooth, waiting for the core's thread.
struct item {
  uint32_t link;
  uint16_t size;                              // 0 if the connection ended
  uint8_t packet[CONFIG_BT_L2CAP_TX_MTU - 3]; // the longest value a write can carry in this build
};

// CONFIG_BT_MAX_CONN slots of the queue are reserved for the ends: this line does not compile if none is left.
typedef char places[ETHER_BLE_MAX_WAITING > CONFIG_BT_MAX_CONN ? 1 : -1];

K_MSGQ_DEFINE(ether_ble_zephyr_waiting, sizeof(struct item), ETHER_BLE_MAX_WAITING, 4);

// ───────────────────────────── Bluetooth's thread ────────────────────────────

static ssize_t written(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf, uint16_t len, uint16_t offset,
                       uint8_t flags) {
  static struct item item;
  (void)attr;
  if (offset) return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
  if (flags & (BT_GATT_WRITE_FLAG_PREPARE | BT_GATT_WRITE_FLAG_EXECUTE)) return BT_GATT_ERR(BT_ATT_ERR_NOT_SUPPORTED);
  if (!len || len > sizeof item.packet) return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
  if (k_msgq_num_free_get(&ether_ble_zephyr_waiting) <= CONFIG_BT_MAX_CONN) return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
  item.link = bt_conn_index(conn) + 1u;
  item.size = len;
  memcpy(item.packet, buf, len);
  (void)k_msgq_put(&ether_ble_zephyr_waiting, &item, K_NO_WAIT);
  return len;
}

// The attributes, in order: the service, `input` (declaration, value), `output` (declaration, value), and the
// descriptor a visitor subscribes to `output` with.
BT_GATT_SERVICE_DEFINE(ether_ble_zephyr_service, BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(ETHER_BLE_SERVICE_BYTES)),
                       BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(ETHER_BLE_INPUT_BYTES),
                                              BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP, BT_GATT_PERM_WRITE, NULL,
                                              written, NULL),
                       BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(ETHER_BLE_OUTPUT_BYTES), BT_GATT_CHRC_NOTIFY,
                                              BT_GATT_PERM_NONE, NULL, NULL, NULL),
                       BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE));

enum { OUTPUT = 4 }; // the value of `output`, among the attributes

// The end goes into the queue after the connection's packets. If the queue is full, it is emptied first.
static void disconnected(struct bt_conn *conn, uint8_t reason) {
  static struct item end;
  (void)reason;
  end.link = bt_conn_index(conn) + 1u;
  end.size = 0;
  if (k_msgq_put(&ether_ble_zephyr_waiting, &end, K_NO_WAIT)) {
    k_msgq_purge(&ether_ble_zephyr_waiting);
    (void)k_msgq_put(&ether_ble_zephyr_waiting, &end, K_NO_WAIT);
  }
}

BT_CONN_CB_DEFINE(ether_ble_zephyr_connections) = { .disconnected = disconnected };

// ───────────────────────────── the core's thread ─────────────────────────────

// Returns the connection behind a link, with a reference that the caller must release, or NULL if there is none.
struct found {
  uint32_t link;
  struct bt_conn *conn;
};
static void match(struct bt_conn *conn, void *data) {
  struct found *found = data;
  if (!found->conn && bt_conn_index(conn) + 1u == found->link) found->conn = bt_conn_ref(conn);
}
static struct bt_conn *connection(uint32_t link) {
  struct found found = { link, NULL };
  bt_conn_foreach(BT_CONN_TYPE_LE, match, &found);
  return found.conn;
}

static size_t room(ether_ble *ble, uint32_t link) {
  struct bt_conn *conn = connection(link);
  uint16_t mtu = conn ? bt_gatt_get_mtu(conn) : 0;
  (void)ble;
  if (conn) bt_conn_unref(conn);
  return mtu > 3 ? mtu - 3u : 0;
}

// Sends one notification. In a dedicated thread, such as the core's, Zephyr waits until it has a buffer. An
// error drops the frame, and the core resends it later.
static bool notify(ether_ble *ble, uint32_t link, const uint8_t *packet, size_t size) {
  struct bt_conn *conn = connection(link);
  bool sent = conn && !bt_gatt_notify(conn, &ether_ble_zephyr_service.attrs[OUTPUT], packet, (uint16_t)size);
  (void)ble;
  if (conn) bt_conn_unref(conn);
  return sent;
}

// Gets the next item of the queue, which stays in place until the next call.
static bool receive(ether_ble *ble, uint32_t *link, const uint8_t **packet, size_t *size, int32_t wait_ms) {
  static struct item item;
  (void)ble;
  if (k_msgq_get(&ether_ble_zephyr_waiting, &item, K_MSEC(wait_ms))) return false;
  *link = item.link;
  *packet = item.packet;
  *size = item.size;
  return true;
}

static const ether_ble_stack stack = { room, notify, receive };
static ether_ble ble; // set up on the first call

ether *ether_ble_zephyr(void) {
  return ble.stack ? &ble.base : ether_ble_init(&ble, &stack);
}

uint32_t ether_ble_zephyr_random(void) {
  uint32_t number;
  if (bt_rand(&number, sizeof number)) number = k_cycle_get_32();
  return number;
}
