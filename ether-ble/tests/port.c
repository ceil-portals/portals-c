// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the Zephyr port against the stubs in tests/zephyr. The device is the port's BLE ether, plugged into a
// core that exposes "lamp", and the visitor is the BLE ether over a fake stack, as in tests/ends.c. The program
// does what Zephyr would: it passes a visitor's packets to the write callback of the service's `input`, ends a
// connection through the callbacks the port registered, and steps the device's loop by hand. This tests the
// port's logic, not its compatibility with Zephyr. Each test prints one line. It exits with 1 if any test fails.
#include "ether-ble-zephyr.h"
#include "try.h"
#include <errno.h>
#include <zephyr/bluetooth/crypto.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>

extern const struct bt_gatt_service_static ether_ble_zephyr_service;
extern struct k_msgq ether_ble_zephyr_waiting;

static const portal_api zephyr_api = ETHER_BLE_ZEPHYR_API(portal_anyone);
static portals_core device;
static ether *device_ether;

static struct bt_conn *conns[CONFIG_BT_MAX_CONN];
static const struct bt_gatt_attr *input, *output;
static bool nomem;              // the next notification returns -ENOMEM
static void (*notified_once)(void); // called once, after the next notification
static unsigned tries, refused; // notifications requested, and writes the port rejected
static bool kept;               // a reference to a connection was kept after a step

// The frames that the device sent since a test last set `sent_count` to 0: how many, and the first of them, joined
// from the packets of the notifications.
static struct {
  size_t length;
  uint8_t bytes[ETHER_BLE_FRAME_SIZE];
} sent[4];
static size_t sent_count;

static void join_sent(const uint8_t *packet, size_t size) {
  static uint8_t frame[ETHER_BLE_FRAME_SIZE];
  static ether_ble_joined joined = { frame, sizeof frame, 0, 0, false };
  if (!ether_ble_join(&joined, packet, size)) return;
  if (sent_count < sizeof sent / sizeof *sent) {
    sent[sent_count].length = joined.length;
    memcpy(sent[sent_count].bytes, frame, joined.length);
  }
  sent_count++;
}

// What the stack would do with a notification: the packet goes to the visitor, on the link of its connection.
static int notified(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *data, uint16_t len) {
  tries++;
  if (attr != output) return -EINVAL;
  if (nomem) {
    nomem = false;
    return -ENOMEM;
  }
  post(&to_visitor, bt_conn_index(conn) + 1u, data, len);
  join_sent(data, len);
  void (*run)(void) = notified_once;
  notified_once = NULL;
  if (run) run();
  return 0;
}

// The device's loop, a step at a time, while the queue holds something, for at most 1,000 steps.
static void drain(void) {
  for (int i = 0; i < 1000 && k_msgq_num_used_get(&ether_ble_zephyr_waiting); i++) ether_step(device_ether, now, 1000);
  kept = kept || standin_refs;
}

// A visitor's packet, written to `input` without response, as Zephyr passes it on.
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
  now += 1000;
  ether_step(device_ether, now, 1000); // nothing waits in the queue
  kept = kept || standin_refs;
}

// A visitor connects at an index, with an ATT MTU.
static void connect_at(uint8_t index, uint16_t mtu) {
  conns[index] = standin_connect(index, mtu);
  visitor_side.room = mtu - 3u;
}

// The connection at an index ends: the stack notifies the port, and the visitor's stack notifies the visitor.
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

// ── the queue ────────────────────────────────────────────────────────────────

// Bluetooth's events, two characters for each: "1+" is a central that connects as link 1, "1a" is a packet that it
// writes, of the one byte 'a', and "1." is the end of its connection.
static void happen(const char *events) {
  for (const char *event = events; *event; event += event[2] ? 3 : 2) {
    uint8_t index = (uint8_t)(event[0] - '1');
    if (event[1] == '+') conns[index] = standin_connect(index, 23);
    else if (event[1] == '.') standin_disconnect(conns[index]);
    else refused += input->write(conns[index], input, event + 1, 1, 0, BT_GATT_WRITE_FLAG_CMD) < 0;
  }
}

// Checks what `receive` returns, until nothing is left, after events that happen while nothing reads the queue. The
// expected items are written like the events.
static void check_queue(const char *what, const char *events, const char *expected) {
  ether_ble *ble = (ether_ble *)device_ether;
  char got[64] = "";
  uint32_t link, who;
  const uint8_t *bytes;
  size_t size, length = 0;
  happen(events);
  while (length + 4 < sizeof got && ble->stack->receive(ble, &link, &who, &bytes, &size, 0))
    length += (size_t)snprintf(got + length, sizeof got - length, "%s%u%c", length ? " " : "", (unsigned)link, size ? bytes[0] : '.');
  check(!strcmp(got, expected), "%s: %s -> %s", what, events, got);
}

// Two more connections of link 1, the first of which ends.
static void two_more(void) {
  happen("1+ 1b 1. 1+ 1c");
}

static void ends_in_the_queue(void) {
  check_queue("a link that ends while the queue is full: the packets and the end of the other link stay, in order, and its own end is returned",
              "1+ 2+ 1a 2b 1c 2d 2e 1f 2. 1. 1+ 1.", "1a 2b 1c 2d 2e 1f 2. 1.");
  check_queue("a link that ends three times: one end is returned for it, and the end of the other link is not lost",
              "1+ 2+ 1a 1b 1c 1d 1e 1f 1. 1+ 1. 1+ 1. 2.", "1a 1b 1c 1d 1e 1f 1. 2.");
  check_queue("a link that ends twice, and connects once more: one end is returned, then only the packets of the last connection",
              "1+ 1a 1. 1+ 1b 1. 1+ 1c", "1a 1. 1c");
  standin_got = two_more;
  check_queue("the same if it ends the second time once the first end has left the queue, before atomic_clear", "1.", "1. 1c");
  standin_cleared = two_more;
  check_queue("if it ends the second time after atomic_clear, each end is returned, with the packets in between", "1.", "1. 1b 1. 1c");
  happen("1.");
  drain();
}

// ── the next central at an index ─────────────────────────────────────────────

// The central at index 0 disconnects, and another one connects there, before the device's loop reads the end. From here
// on `tries` counts the notifications to the new central.
static void replace_central(void) {
  standin_disconnect(conns[0]);
  connect_at(0, 23);
  tries = 0;
}

// A central calls the lamp and disconnects before it has the whole reply: in the first round before the device reads
// the call, and in the second after the first packet of the reply, which takes 3 packets.
static void next_central(void) {
  ether_ble *ble = (ether_ble *)device_ether;
  packet p;
  for (int round = 0; round < 2; round++) {
    connect_at(0, 23);
    uint32_t visit = visit_and_call(1, NULL, 0);
    unsigned closed = closes;
    ask(0, visit, "hello", PORTAL_NONE);
    ether_step(visitor_ether, now, 1000);
    while (next_packet(&to_device, &p)) write_input(&p);
    if (round) notified_once = replace_central;
    else replace_central();
    bool absent = round || !ble->stack->room(ble, 1);
    drain();
    bool none = !notified_once && !tries && closes == closed + 1 && closed_with == PORTAL_GONE;
    calls[0].index = 0;
    clear(&to_visitor, 1);
    post(&to_visitor, 1, NULL, 0);
    settle(0);
    check(visit && absent && none && ble->stack->room(ble, 1) == 20 && visit_and_call(1, NULL, 0),
          "a central disconnects %s, and another connects at its index: the new one gets nothing of the reply, and is answered when it enters",
          round ? "after the first packet of a reply" : "before its call is read");
    disconnect_at(0);
  }
}

// ── the random numbers ───────────────────────────────────────────────────────
// The steps that use random numbers, on a core with no medium. `plain` is the core's own table, with a `random` that
// counts its calls. `ported` is the same table with the three members of the port.

static unsigned used;
static uint32_t count(void) {
  used++;
  return 1;
}
static void drop(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  (void)link, (void)frame, (void)length, (void)core;
}
static const portal_api plain = { .etherSend = drop, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                  .allow = portal_anyone, .random = count, PORTAL_CBOR, PORTAL_OPERATIONS };
static portal_api ported; // set up by numbers

// The steps. Each returns true if the connection began.
static bool hosts(portals_core *core) {
  return getFromState(core, api)->begin(portal_bytes_of("lamp"), true, 1, 0, core) != NULL;
}
static bool visits(portals_core *core) {
  return getFromState(core, api)->begin(portal_bytes_of("lamp"), false, 1, 0, core) != NULL;
}
static bool enters(portals_core *core) {
  return portal_open(core, "lamp", 1) != 0;
}
static bool enters_no_id(portals_core *core) {
  return portal_open(core, "", 1) != 0;
}

// Returns true if a step uses this many numbers in the core's own members, and the port draws as many for it.
static bool uses(unsigned numbers, bool (*step)(portals_core *core)) {
  portals_core own = { .api = &plain }, port = { .api = &ported };
  used = 0;
  standin_rand_asked = 0;
  return step(&own) && used == numbers && step(&port) && standin_rand_asked == numbers * sizeof(uint32_t);
}

// Runs a step that draws numbers. Returns true if the connection began or not, as expected, and none of the numbers is
// left: the memory that bt_rand wrote to is zero, and `random` calls k_panic.
static bool leaves_nothing(portals_core *core, bool (*step)(portals_core *core), bool expected) {
  jmp_buf here;
  standin_rand_asked = 0;
  volatile bool right = step(core) == expected && standin_rand_asked; // volatile, because it is read after a longjmp
  for (size_t i = 0; i < standin_rand_asked; i++) right = right && !standin_rand_at[i];
  standin_panic = &here;
  if (!setjmp(here)) {
    (void)zephyr_api.random();
    right = false; // it returned
  }
  standin_panic = NULL;
  return right;
}

// An error of bt_rand is negative if it comes from the stack, and positive if it comes from the controller.
static const int errors[] = { -EIO, 0x0c };

static void numbers(void) {
  static portals_core core;
  portal_api expected = ETHER_API(portal_anyone, ether_ble_zephyr_drawn);
  expected.begin = ether_ble_zephyr_begin;
  expected.open = ether_ble_zephyr_open;
  check(!memcmp(&zephyr_api, &expected, sizeof expected), "ETHER_BLE_ZEPHYR_API is ETHER_API with the port's own random, begin and open");

  ported = plain;
  ported.random = zephyr_api.random;
  ported.begin = zephyr_api.begin;
  ported.open = zephyr_api.open;
  check(uses(1, hosts) && uses(0, visits) && uses(16, enters),
        "the core's own members use 1 random number for a connection that they host, 0 for a visit's begin and 16 for portal_open, "
        "and the port draws as many");

  setInState(&core, api, &ported);
  bool used_up = leaves_nothing(&core, hosts, true), opened = leaves_nothing(&core, enters, true);
  const char *id = getFromState(&getFromState(&core, connections)[1], id); // the visit's, in the second slot
  int different = 0;
  for (const char *digit = "0123456789abcdef"; *digit; digit++) different += memchr(id, *digit, 16) != NULL;
  bool unused = leaves_nothing(&core, enters_no_id, false), failing = true;
  for (size_t i = 0; i < 2; i++) {
    standin_rand = errors[i];
    failing = leaves_nothing(&core, hosts, false) && failing;
    failing = leaves_nothing(&core, enters, false) && failing;
  }
  standin_rand = 0;
  while (visits(&core)) continue; // every slot holds a visit
  unused = leaves_nothing(&core, hosts, false) && unused;
  check(used_up && opened, "after a step that used its random numbers, they are zero and `random` calls k_panic");
  check(unused, "the same after a step that did not use them: no slot is free, or the name is not an id");
  check(failing, "the same after bt_rand failed, and no connection began");
  check(different > 4, "the id of a visit is made of different numbers: %d different digits among its 16", different);
}

// ── bt_rand failing, with a visitor ──────────────────────────────────────────

// Copies the id of one of the visitor's visits.
static void id_of(uint32_t visit, char *id) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *c = &getFromState(&visitor, connections)[i];
    if (visit && getFromState(c, handle) == visit) snprintf(id, PORTAL_ID_SIZE + 1, "%.*s", (int)getFromState(c, id_length), getFromState(c, id));
  }
}

// Returns true if a frame that the device sent is the ended frame of the lamp to this id: [3, "lamp", id, code].
static bool sent_ended(size_t at, const char *id, portal_code code) {
  uint8_t room[64];
  portal_writer w = PORTAL_WRITER(room);
  portal_write(&w, PORTAL_LIST, 4);
  portal_write(&w, PORTAL_UINT, 3);
  portal_write_text(&w, "lamp");
  portal_write_text(&w, id);
  portal_write(&w, PORTAL_UINT, code);
  return sent[at].length == w.length && !memcmp(sent[at].bytes, room, w.length);
}

// Returns the number of connections that the device holds.
static int held(void) {
  int connections_held = 0;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) connections_held += getFromState(&getFromState(&device, connections)[i], handle) != 0;
  return connections_held;
}

// A visitor enters, calls the lamp, and disappears: its ended frame is lost, and the device keeps the connection.
static bool disappears(char *id) {
  uint32_t visit = visit_and_call(1, NULL, 0);
  id_of(visit, id);
  portal_close(&visitor, visit);
  clear(&to_device, 1);
  return visit != 0;
}

// A visitor enters while bt_rand fails. Returns true if it was rejected with failed.
static bool rejected(char *id) {
  unsigned closed = visitor_closes;
  uint32_t visit = enter(0, 1);
  id_of(visit, id);
  sent_count = 0;
  return visit && settle(1) && visitor_closes == closed + 1 && visitor_closed_with == PORTAL_FAILED;
}

static void enter_while_failing(void) {
  static const size_t one_byte[] = { 1 };
  static portals_core before;
  char id[PORTAL_ID_SIZE + 1] = "", quiet[PORTAL_ID_SIZE + 1] = "";
  const ether_ble *ble = (const ether_ble *)device_ether;

  connect_at(0, 247);
  portal_expose(&visitor, "phone", "a phone", PORTAL_ACTIONS(lamp_actions), NULL);
  memcpy(&before, &device, sizeof device);
  bool none = true;
  for (size_t i = 0; i < 2; i++) {
    standin_rand = errors[i];
    none = rejected(id) && sent_count == 1 && sent_ended(0, id, PORTAL_FAILED) && none;
    none = !portal_open(&device, "phone", 1) && none;
    device_rests();
    none = none && sent_count == 1 && ble->listened == 1;
  }
  none = none && !memcmp(before.connections, device.connections, sizeof before.connections) && before.serial == device.serial;
  check(none, "bt_rand failing: a visitor gets the ended frame with failed and nothing else, portal_open returns 0 and sends nothing, "
              "and no connection begins");

  standin_rand = 0;
  unsigned opened = opens;
  bool again = visit_and_call(1, one_byte, 1) != 0 && portal_open(&device, "phone", 1) != 0;
  device_rests();
  check(again && settle(0) && opens == opened + 2, "bt_rand working again: a visitor is accepted, and so is the device's own visit");
  disconnect_at(0);

  connect_at(0, 247);
  bool ready = disappears(quiet);
  for (int i = 0; i < PORTAL_QUIET_TICKS; i++) device_rests();
  unsigned closed = closes;
  uint32_t serial = getFromState(&device, serial);
  standin_rand = -EIO;
  check(ready && held() == 1 && rejected(id) && sent_count == 2 && sent_ended(0, quiet, PORTAL_GONE) && sent_ended(1, id, PORTAL_FAILED) &&
          closes == closed + 1 && closed_with == PORTAL_GONE && !held() && getFromState(&device, serial) == serial,
        "bt_rand failing while a connection is quiet: the quiet one ends with gone, then the visitor gets failed, and no connection begins");

  standin_rand = 0;
  ready = disappears(quiet); // the one in the first slot, which the core ends first
  while (ready && held() < PORTAL_MAX_CONNECTIONS) ready = disappears(id);
  for (int i = 0; i < PORTAL_QUIET_TICKS; i++) device_rests();
  closed = closes;
  serial = getFromState(&device, serial);
  standin_rand = -EIO;
  standin_rand_good = 1; // the first draw works, and `begin` finds no free slot
  standin_rand_asked = 0;
  check(ready && rejected(id) && standin_rand_asked == 2 * sizeof(uint32_t) && sent_count == 2 && sent_ended(0, quiet, PORTAL_GONE) &&
          sent_ended(1, id, PORTAL_FAILED) && closes == closed + 1 && closed_with == PORTAL_GONE && held() == PORTAL_MAX_CONNECTIONS - 1 &&
          getFromState(&device, serial) == serial,
        "bt_rand failing only once a quiet connection gave up its slot: the same two frames, and no connection begins");
  standin_rand = 0;
  disconnect_at(0);

  check(!standin_cycles, "the cycle counter is never read");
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
  numbers();
  if (!start() || !ether_plug(device_ether, &device, &zephyr_api)) return 3;
  ether_on_event(device_ether, serve);
  if (!check(shaped(), "the service %s: input written with and without response, output notified, and the descriptor to subscribe with",
             ETHER_BLE_SERVICE))
    return verdict("the Zephyr port against stand-ins");
  ends_in_the_queue();

  connect_at(0, 23);
  uint32_t early = enter(0, 1);
  bool unheard = early && !settle(3) && entering[0] == early && !tries && !k_msgq_num_used_get(&ether_ble_zephyr_waiting);
  portal_close(&visitor, early);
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
  check(opens && !last_open.who, "the port identifies nobody: the core gets 0 as the sender of a frame");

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
  ether_step(visitor_ether, now, 1000);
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
  ask(0, visit, "echo", some(0, 100)); // the reply takes 8 packets at an MTU of 23
  ether_step(visitor_ether, now, 1000);
  device_reads();
  bool given_up = tries == 1 && !to_visitor.count;
  again = settle(400) && answered(0, PORTAL_OK, some(0, 100));
  check(given_up && again, "bt_gatt_notify answering -ENOMEM: the frame is given up at once, after its first packet, and it comes again later");

  ask(0, visit, "echo", some(0, 400));
  ether_step(visitor_ether, now, 1000);
  while (next_packet(&to_device, &p)) write_input(&p); // the queue accepts what fits
  closed = closes;
  standin_disconnect(conns[0]); // this end takes a slot reserved for the ends
  connect_at(1, 23);
  standin_disconnect(conns[1]); // and this one the last slot
  connect_at(0, 23);
  standin_disconnect(conns[0]); // and this one needs none
  uint32_t waiting = k_msgq_num_used_get(&ether_ble_zephyr_waiting);
  drain();
  calls[0].index = 0;
  clear(&to_visitor, 1);
  post(&to_visitor, 1, NULL, 0);
  settle(0);
  check(waiting == ETHER_BLE_MAX_WAITING && closes == closed + 1 && closed_with == PORTAL_GONE,
        "a link that ends again while the queue is full: the queue keeps its items, and the visit on the link closes once");

  next_central();
  enter_while_failing();

  check(!kept && !standin_refs, "no reference to a connection is kept after a step");
  return verdict("the Zephyr port against stand-ins");
}
