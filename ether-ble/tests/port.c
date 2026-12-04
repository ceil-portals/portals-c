// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tries the Zephyr port against the stand-ins in tests/zephyr. The device is the port's BLE ether, plugged into a
// core that exposes "lamp", and the visitor is the BLE ether over a made-up stack, as in tests/ends.c. The program
// does what Zephyr would: it hands a visitor's packets to the write callback of the service's `input`, ends a
// connection through the callbacks the port registered, and steps the device's loop by hand. This shows the
// port's logic, not its fit to Zephyr, with which it has not been built. Each thing checked is one line. It ends
// with 1 when one is not right.
#include "ether-ble-zephyr.h"
#include "try.h"
#include <errno.h>
#include <zephyr/bluetooth/crypto.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>

extern const struct bt_gatt_service_static ether_ble_zephyr_service;
extern struct k_msgq ether_ble_zephyr_waiting;

static const portal_api zephyr_api = ETHER_API(portal_anyone, ether_ble_zephyr_random);
static portals_core device;
static ether *device_ether;

static struct bt_conn *conns[CONFIG_BT_MAX_CONN];
static const struct bt_gatt_attr *input, *output;
static bool nomem;              // the next notification answers -ENOMEM
static unsigned tries, refused; // notifications asked for, and writes the port refused
static bool kept;               // a reference to a connection was kept after a step

// What the stack would do with a notification: the packet goes to the visitor, on the link of its connection.
static int notified(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *data, uint16_t len) {
  tries++;
  if (attr != output) return -EINVAL;
  if (nomem) {
    nomem = false;
    return -ENOMEM;
  }
  post(&to_visitor, bt_conn_index(conn) + 1u, data, len);
  return 0;
}

// The device's loop, a step at a time, while the queue holds something.
static void drain(void) {
  while (k_msgq_num_used_get(&ether_ble_zephyr_waiting)) ether_step(device_ether, 1000);
  kept = kept || standin_refs;
}

// A visitor's packet, written to `input` without response, as Zephyr hands it on.
static ssize_t write_input(const packet *p) {
  ssize_t result = input->write(conns[p->link - 1], input, p->bytes, (uint16_t)p->size, 0, BT_GATT_WRITE_FLAG_CMD);
  refused += result < 0;
  return result;
}

static bool device_moves(void) {
  packet p;
  if (!next_packet(&to_device, &p)) return false;
  write_input(&p);
  drain();
  return true;
}
static void device_rests(void) {
  ether_step(device_ether, 1000); // nothing waits in the queue: a silence
  kept = kept || standin_refs;
}

// A visitor connects at an index, with an ATT MTU.
static void connect_at(uint8_t index, uint16_t mtu) {
  conns[index] = standin_connect(index, mtu);
  visitor_side.room = mtu - 3u;
}

// The connection at an index ends: the stack tells the port, and the visitor's stack tells the visitor.
static void disconnect_at(uint8_t index) {
  clear(&to_device, index + 1u);
  clear(&to_visitor, index + 1u);
  standin_disconnect(conns[index]);
  drain();
  post(&to_visitor, index + 1u, NULL, 0);
  settle(0);
}

static bool is_128(const struct bt_uuid *uuid, const uint8_t *bytes) {
  return uuid->type == BT_UUID_TYPE_128 && !memcmp(((const struct bt_uuid_128 *)uuid)->val, bytes, 16);
}
static bool is_16(const struct bt_uuid *uuid, uint16_t value) {
  return uuid->type == BT_UUID_TYPE_16 && ((const struct bt_uuid_16 *)uuid)->val == value;
}
static uint8_t properties(const struct bt_gatt_attr *declaration) {
  return ((const struct bt_gatt_chrc *)declaration->user_data)->properties;
}

// The service as a visitor finds it: the primary service, `input` written with and without response, `output`
// notified, and right after it the descriptor a visitor subscribes with.
static bool shaped(void) {
  static const uint8_t service[] = { ETHER_BLE_SERVICE_BYTES }, in[] = { ETHER_BLE_INPUT_BYTES }, out[] = { ETHER_BLE_OUTPUT_BYTES };
  const struct bt_gatt_attr *a = ether_ble_zephyr_service.attrs;
  return ether_ble_zephyr_service.attr_count == 6 && is_16(a[0].uuid, 0x2800) && is_128(a[0].user_data, service) &&
         is_16(a[1].uuid, 0x2803) && properties(&a[1]) == (BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP) &&
         is_128(a[2].uuid, in) && a[2].write && a[2].perm == BT_GATT_PERM_WRITE && is_16(a[3].uuid, 0x2803) &&
         properties(&a[3]) == BT_GATT_CHRC_NOTIFY && is_128(a[4].uuid, out) && !a[4].write && is_16(a[5].uuid, 0x2902) &&
         a[5].perm == (BT_GATT_PERM_READ | BT_GATT_PERM_WRITE);
}

static bool refuses(uint16_t len, uint16_t offset, uint8_t flags, int error) {
  static const uint8_t bytes[300] = { 0x80, 0xaa };
  return input->write(conns[0], input, bytes, len, offset, flags) == BT_GATT_ERR(error);
}

int main(void) {
  static const size_t sizes[] = { 0, 1, 18, 19, 20, 200, 400 }, one_byte[] = { 1 };
  static const uint16_t mtus[] = { 23, 247 };
  static const uint8_t frame[] = { 0x80, 0xaa };
  packet p;
  standin_notify = notified;
  input = &ether_ble_zephyr_service.attrs[2];
  output = &ether_ble_zephyr_service.attrs[4];
  device_ether = ether_ble_zephyr();
  if (!start() || !ether_plug(device_ether, &device, &zephyr_api)) return 3;
  ether_on_event(device_ether, serve);
  if (!check(shaped(), "the service %s: input written with and without response, output notified, and the descriptor to subscribe with",
             ETHER_BLE_SERVICE))
    return verdict("the Zephyr port against stand-ins");

  connect_at(0, 23);
  uint32_t early = enter(0, 1);
  bool unheard = early && !settle(3) && entering[0] == early && !tries && !k_msgq_num_used_get(&ether_ble_zephyr_waiting);
  portal_leave(&visitor, early);
  entering[0] = 0;
  settle(0);
  check(unheard && !tries, "before anything is exposed: what is written to input still leaves the queue, is dropped, and nothing is notified");
  disconnect_at(0);
  portal_expose(&device, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);

  for (size_t i = 0; i < 2; i++) {
    connect_at(0, mtus[i]);
    check(visit_and_call(1, sizes, 7), "an ATT MTU of %u: entering, @describe, hello, echo of 0, 1, 18, 19, 20, 200 and 400 bytes", mtus[i]);
    disconnect_at(0);
  }

  connect_at(0, 23);
  bool refusals = refuses(2, 1, 0, BT_ATT_ERR_INVALID_OFFSET) && refuses(0, 0, 0, BT_ATT_ERR_INVALID_ATTRIBUTE_LEN) &&
                  refuses(CONFIG_BT_L2CAP_TX_MTU - 2, 0, 0, BT_ATT_ERR_INVALID_ATTRIBUTE_LEN) &&
                  refuses(2, 0, BT_GATT_WRITE_FLAG_PREPARE, BT_ATT_ERR_NOT_SUPPORTED) &&
                  refuses(2, 0, BT_GATT_WRITE_FLAG_EXECUTE, BT_ATT_ERR_NOT_SUPPORTED) && !k_msgq_num_used_get(&ether_ble_zephyr_waiting);
  ssize_t taken = input->write(conns[0], input, frame, sizeof frame, 0, 0);
  drain();
  check(refusals && taken == 2, "writes with an offset, empty, over %d bytes, or prepared are refused with their ATT errors; a write with response is taken",
        CONFIG_BT_L2CAP_TX_MTU - 3);

  uint32_t visit = visit_and_call(1, NULL, 0);
  ask(0, visit, "echo", some(0, 400)); // about 24 packets at an MTU of 23
  ether_step(visitor_ether, 1000);
  size_t count = to_device.count;
  refused = 0;
  while (next_packet(&to_device, &p)) write_input(&p); // all of them before the device's next step
  unsigned dropped = refused;
  drain();
  bool again = settle(400) && answered(0, PORTAL_OK, some(0, 400));
  check(visit && dropped == count - (ETHER_BLE_MAX_WAITING - CONFIG_BT_MAX_CONN) && again,
        "%zu packets before the device's next step, with places for %d: %u refused, and the frame comes again and is answered once", count,
        ETHER_BLE_MAX_WAITING - CONFIG_BT_MAX_CONN, dropped);

  unsigned closed = closes;
  disconnect_at(0);
  bool close = closes == closed + 1 && closed_with == PORTAL_GONE && !strcmp(closed_saying, "the Bluetooth connection ended");
  connect_at(1, 23);
  bool other = visit_and_call(2, one_byte, 1);
  disconnect_at(1);
  connect_at(0, 23);
  visit = visit_and_call(1, one_byte, 1);
  check(close && other && visit, "the end of a connection: PORTAL_CLOSE with gone, the one place for a link is free for another index, "
                                 "and a new visitor on the same index is answered");

  nomem = true;
  tries = 0;
  ask(0, visit, "echo", some(0, 100)); // the answer takes 8 packets at an MTU of 23
  ether_step(visitor_ether, 1000);
  while (device_moves()) continue;
  bool given_up = tries == 1 && !to_visitor.count;
  again = settle(400) && answered(0, PORTAL_OK, some(0, 100));
  check(given_up && again, "bt_gatt_notify answering -ENOMEM: the frame is given up at once, after its first packet, and it comes again later");

  standin_rand = -EIO;
  uint32_t number = ether_ble_zephyr_random();
  standin_rand = 0;
  check(number && number == standin_cycles, "bt_rand failing: the clock's count stands in, %u", (unsigned)number);

  ask(0, visit, "echo", some(0, 400));
  ether_step(visitor_ether, 1000);
  while (next_packet(&to_device, &p)) write_input(&p); // the queue takes what it takes
  closed = closes;
  standin_disconnect(conns[0]); // this end takes a place kept for the ends
  connect_at(1, 23);
  standin_disconnect(conns[1]); // and this one the last place
  connect_at(0, 23);
  standin_disconnect(conns[0]); // and this one finds none
  uint32_t waiting = k_msgq_num_used_get(&ether_ble_zephyr_waiting);
  drain();
  calls[0].index = 0;
  clear(&to_visitor, 1);
  post(&to_visitor, 1, NULL, 0);
  settle(0);
  check(waiting == 1 && closes == closed + 1 && closed_with == PORTAL_GONE,
        "an end that finds the queue full: the queue is emptied, the end is put, and the visit on its link closes");

  check(!kept && !standin_refs, "no reference to a connection is kept after a step");
  return verdict("the Zephyr port against stand-ins");
}
