// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The Bluetooth LE ether on Zephyr: the stack under ether-ble.h. Bluetooth's own threads only queue what
// arrives: a packet a visitor wrote, or the end of a connection. The core's thread takes them one at a time in
// `receive`, and its frames are sent as notifications. A link is a connection's index plus one. The random
// numbers of the core's connections come from bt_rand, through three members of the core's table.
#include "ether-ble-zephyr.h"
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/crypto.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>

// An item that arrived from Bluetooth, waiting for the core's thread.
struct item {
  uint32_t link, who;                         // where it came from, and a packet's sender
  uint32_t earlier;                           // how many connections ended at a packet's index before it was written
  uint16_t size;                              // 0 if the connection ended
  uint8_t packet[CONFIG_BT_L2CAP_TX_MTU - 3]; // the longest value a write can carry in this build
};

// CONFIG_BT_MAX_CONN slots of the queue are reserved for the ends: this line does not compile if none is left.
typedef char places[ETHER_BLE_MAX_WAITING > CONFIG_BT_MAX_CONN ? 1 : -1];

K_MSGQ_DEFINE(ether_ble_zephyr_waiting, sizeof(struct item), ETHER_BLE_MAX_WAITING, 4);

// The connections that ended, counted for each index.
//
// An end always fits in the queue: packets never use the CONFIG_BT_MAX_CONN reserved slots, one for each index, and at
// most one end of each index waits. If a connection ends while the end of an earlier one at its index still waits,
// nothing is put: that end is returned for both, and `receive` drops the packets of the later connection, which are
// behind it.
//
// Bluetooth's threads and the core's thread share the queue, which has its own lock, and `waiting`, which each changes
// in one atomic operation. `disconnected` puts an end only if atomic_inc returned 0, and `receive` calls atomic_clear
// after it got that end from the queue. So a connection that ends before the atomic_clear is in the number that it
// returns, and one that ends later puts its own end. `written` can read `total` without an atomic operation, because an
// index gets its next connection only after `disconnected` has returned.
static struct {
  uint32_t total;    // all of them. Only Bluetooth's threads use it
  uint32_t returned; // the ones whose end `receive` returned. Only the core's thread uses it
  atomic_t waiting;  // the ones whose end it did not return yet
} ends[CONFIG_BT_MAX_CONN];

// ───────────────────────────── Bluetooth's threads ───────────────────────────

static ssize_t written(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf, uint16_t len, uint16_t offset,
                       uint8_t flags) {
  static struct item item;
  uint8_t at = bt_conn_index(conn);
  (void)attr;
  if (offset) return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
  if (flags & (BT_GATT_WRITE_FLAG_PREPARE | BT_GATT_WRITE_FLAG_EXECUTE)) return BT_GATT_ERR(BT_ATT_ERR_NOT_SUPPORTED);
  if (!len || len > sizeof item.packet) return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
  if (k_msgq_num_free_get(&ether_ble_zephyr_waiting) <= CONFIG_BT_MAX_CONN) return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
  item.link = at + 1u;
  // `who` is set here, at the time of the write: when `receive` gets the item, another central can have this index. It
  // is 0, for nobody, because the link is not authenticated.
  item.who = 0;
  item.earlier = ends[at].total;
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

// The end goes into the queue after the connection's packets, unless an earlier end of its index waits there.
static void disconnected(struct bt_conn *conn, uint8_t reason) {
  static struct item end;
  uint8_t at = bt_conn_index(conn);
  (void)reason;
  end.link = at + 1u;
  end.size = 0;
  ends[at].total++;
  if (!atomic_inc(&ends[at].waiting)) (void)k_msgq_put(&ether_ble_zephyr_waiting, &end, K_NO_WAIT);
}

BT_CONN_CB_DEFINE(ether_ble_zephyr_connections) = { .disconnected = disconnected };

// ───────────────────────────── the core's thread ─────────────────────────────

// Returns the connection behind a link, with a reference that the caller must release, or NULL if there is none.
//
// There is none while an end of the link waits in the queue: what the core sends then is for the central that has
// disconnected, and another one may have its index already. `waiting` is read while bt_conn_foreach holds a reference
// to the connection, so its index cannot pass to another one between that and bt_conn_ref.
struct found {
  uint32_t link;
  struct bt_conn *conn;
};
static void match(struct bt_conn *conn, void *data) {
  struct found *found = data;
  if (found->conn || bt_conn_index(conn) + 1u != found->link || atomic_get(&ends[found->link - 1].waiting)) return;
  found->conn = bt_conn_ref(conn);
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

// Gets the next item of the queue, which stays in place until the next call. A packet of a connection whose end was
// already returned is dropped. It was in the queue before that end was returned, so only the last k_msgq_get can wait.
static bool receive(ether_ble *ble, uint32_t *link, uint32_t *who, const uint8_t **packet, size_t *size, int32_t wait_ms) {
  static struct item item;
  (void)ble;
  do {
    if (k_msgq_get(&ether_ble_zephyr_waiting, &item, K_MSEC(wait_ms))) return false;
  } while (item.size && item.earlier != ends[item.link - 1].returned);
  if (!item.size) ends[item.link - 1].returned += (uint32_t)atomic_clear(&ends[item.link - 1].waiting);
  *link = item.link;
  *who = item.who;
  *packet = item.packet;
  *size = item.size;
  return true;
}

static const ether_ble_stack stack = { room, notify, receive };
static ether_ble ble; // set up on the first call

ether *ether_ble_zephyr(void) {
  return ble.stack ? &ble.base : ether_ble_init(&ble, &stack);
}

// ───────────────────────────── random numbers ────────────────────────────────
// The core's `random` cannot report a failure, so the numbers of a step are drawn before the step, and a step
// without its numbers does not begin. They are zeroed when it returns: a number that was not used is never
// returned later. bt_rand may write a part of them before it fails, and that part is zeroed too. `random` gets no
// core, so the numbers are static, and only one core can use them: the one on this ether, in its thread.

static uint32_t drawn[16]; // portal_op_open uses 16 numbers, and portal_op_begin uses 1 for a hosted connection
static size_t left;        // how many of them were not returned yet

static bool draw(size_t count) {
  if (bt_rand(drawn, count * sizeof *drawn)) return false;
  left = count;
  return true;
}

static void discard(void) {
  memset(drawn, 0, sizeof drawn);
  left = 0;
}

// A visit of this side uses no number here: the ones that `open` drew are for its id.
portal_connection *ether_ble_zephyr_begin(portal_bytes name, bool hosted, uint32_t link, uint32_t who, portals_core *core) {
  if (!hosted) return portal_op_begin(name, hosted, link, who, core);
  portal_connection *c = draw(1) ? portal_op_begin(name, hosted, link, who, core) : NULL;
  discard();
  return c;
}

uint32_t ether_ble_zephyr_open(const char *name, uint32_t link, portals_core *core) {
  uint32_t connection = draw(16) ? portal_op_open(name, link, core) : 0;
  discard();
  return connection;
}

uint32_t ether_ble_zephyr_drawn(void) {
  while (!left) k_panic(); // a loop, because the compiler does not know that k_panic never returns
  return drawn[--left];
}
