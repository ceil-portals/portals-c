// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the BLE ether end to end: two cores in one program, each plugged into its own BLE ether over a fake
// stack. The device exposes "lamp", and the visitor enters it. Each test prints one line. It exits with 1 if any
// test fails.
#include "try.h"

static portals_core device;
static made_up device_side = { .from = &to_device, .to = &to_visitor, .room = 20 };
static ether_ble device_ble;
static ether *device_ether; // the device's BLE ether, set up first in main

static bool device_moves(void) {
  if (!to_device.count) return false;
  ether_step(device_ether, now, 1000);
  return true;
}
static void device_rests(void) {
  now += 1000;
  ether_step(device_ether, now, 1000);
}

// The Bluetooth connection of a link ends: its packets in the air are lost, and each side's stack reports it.
static void hang_up(uint32_t link) {
  clear(&to_device, link);
  clear(&to_visitor, link);
  post(&to_device, link, NULL, 0);
  post(&to_visitor, link, NULL, 0);
  settle(0);
}

// Returns true if no connection of the device is on the link.
static bool none_on(uint32_t link) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *c = &getFromState(&device, connections)[i];
    if (getFromState(c, handle) && getFromState(c, link) == link) return false;
  }
  return true;
}

// Returns true if the device's ether holds no slot for a link.
static bool no_place(void) {
  for (size_t i = 0; i < ETHER_BLE_MAX_LINKS; i++)
    if (device_ble.links[i]) return false;
  return true;
}

// A visit through link 1 while the device listens for nothing: what it sends is dropped there, nothing is
// passed on, and nothing replies. The visitor then leaves.
static bool unheard(void) {
  unsigned sent = device_side.sent;
  uint32_t visit = enter(0, 1);
  bool right = visit && !settle(3) && entering[0] == visit && device_side.sent == sent && !to_device.count && none_on(1) &&
               no_place() && !device_ble.listened;
  portal_close(&visitor, visit);
  entering[0] = 0;
  settle(0);
  return right && device_side.sent == sent && no_place();
}

int main(void) {
  static const size_t rooms[] = { 20, 23, 185, 244, 512 }, sizes[] = { 0, 1, 18, 19, 20, 200, 400 }, lossy[] = { 0, 1, 19, 100 },
                      one_byte[] = { 1 };
  static air rest;
  device_ether = ether_ble_init(&device_ble, &made_up_stack);
  device_ble.context = &device_side;
  if (!start() || !ether_plug(device_ether, &device, &api)) return 3;
  ether_on_event(device_ether, serve);

  check(unheard(), "before anything is exposed nothing is listened for: what arrives is dropped, and nothing is handed on");
  portal_expose(&device, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);

  for (size_t d = 0; d < 5; d++)
    for (size_t v = 0; v < 5; v++) {
      unsigned closed = closes;
      device_side.room = rooms[d];
      visitor_side.room = rooms[v];
      uint32_t visit = visit_and_call(1, sizes, 7);
      portal_close(&visitor, visit);
      bool left = settle(400) && closes == closed + 1 && closed_with == PORTAL_GONE;
      check(visit && left, "rooms %zu and %zu: entering, @describe, hello, echo of 0, 1, 18, 19, 20, 200 and 400 bytes, and leaving",
            rooms[d], rooms[v]);
      hang_up(1);
    }

  device_side.room = visitor_side.room = 2;
  check(visit_and_call(1, one_byte, 1), "room 2 on both sides, a byte of the frame in each packet: entering, @describe, hello, echo of 1 byte");
  hang_up(1);

  // Every n-th packet lost. The room is such that the largest frame takes n - 1 packets, the most that can get through.
  for (unsigned n = 2; n <= 7; n++)
    for (int way = 0; way < 2; way++) {
      made_up *losing = way ? &device_side : &visitor_side;
      unsigned before = served;
      device_side.room = visitor_side.room = 1 + (150 + n - 2) / (n - 1);
      losing->sent = 0;
      losing->lose = n;
      uint32_t visit = visit_and_call(1, lossy, 4);
      losing->lose = 0;
      check(visit && served == before + 5, "1 packet in %u lost on the way to the %s, at room %zu: every call answered once, and served once",
            n, way ? "visitor" : "device", device_side.room);
      hang_up(1);
    }

  device_side.room = visitor_side.room = 20;
  uint32_t visit = visit_and_call(1, NULL, 0);
  unsigned sent = visitor_side.sent;
  visitor_side.fail = 2;
  ask(0, visit, "echo", some(0, 100)); // 8 packets at room 20
  ether_step(visitor_ether, now, 1000);
  bool cut_short = visitor_side.sent == sent + 2 && to_device.count == 1;
  bool again = settle(400) && answered(0, PORTAL_OK, some(0, 100));
  sent = device_side.sent;
  device_side.fail = 2;
  ask(0, visit, "echo", some(1, 100));
  ether_step(visitor_ether, now, 1000);
  device_reads();
  cut_short = cut_short && device_side.sent == sent + 2 && to_visitor.count == 1;
  again = again && settle(400) && answered(0, PORTAL_OK, some(1, 100));
  check(visit && cut_short && again, "`send` answering false at the second packet of a frame, on each side: nothing more of the frame is sent, "
                                     "and it comes again");

  visitor_side.room = 4; // 3 bytes of the frame per packet: 384 bytes at most
  sent = visitor_side.sent;
  ask(0, visit, "echo", some(0, 400));
  ether_step(visitor_ether, now, 1000);
  bool none_left = visitor_side.sent == sent;
  visitor_side.room = 20;
  check(none_left && settle(400) && answered(0, PORTAL_OK, some(0, 400)),
        "a frame that needs more than 128 packets: no packet of it leaves, and at a room that holds it the call is answered");

  unsigned before = served;
  ask(0, visit, "echo", some(0, 600)); // a frame of about 650 bytes, where the device accepts 512
  bool dropped = !settle(5) && served == before && !calls[0].replies;
  calls[0].index = 0;
  portal_close(&visitor, visit);
  settle(400);
  check(dropped && visit_and_call(1, one_byte, 1),
        "a frame longer than the device takes: dropped, and the call is not served; after that visitor left, a new visit is answered");
  hang_up(1);

  visit = visit_and_call(1, one_byte, 1);
  unsigned closed = closes, told = visitor_closes;
  sent = device_side.sent;
  hang_up(1);
  check(visit && closes == closed + 1 && closed_with == PORTAL_GONE && !strcmp(closed_saying, "the Bluetooth connection ended") &&
          visitor_closes == told + 1 && visitor_closed_with == PORTAL_GONE && device_side.sent == sent,
        "the link ending: each side's handle gets PORTAL_CLOSE with gone, the device's with \"%s\", and nothing is sent", closed_saying);

  bool rounds = true;
  for (int round = 0; round < 10; round++) {
    closed = closes;
    rounds = visit_and_call(1, one_byte, 1) && rounds;
    hang_up(1);
    rounds = rounds && closes == closed + 1;
  }
  check(rounds && visit_and_call(1, one_byte, 1),
        "ten rounds of entering and the link ending, with places for two connections: each closes, and the eleventh visitor is answered");
  hang_up(1);

  visit = visit_and_call(1, NULL, 0);
  ask(0, visit, "echo", some(0, 100)); // 8 packets at room 20
  ether_step(visitor_ether, now, 1000);
  for (int i = 0; i < 3; i++) device_moves(); // three of them arrive
  rest = to_device;
  calls[0].index = 0;
  hang_up(1);
  before = served;
  sent = device_side.sent;
  to_device = rest; // the rest of that frame, on the same link, connected again
  device_reads();
  check(visit && served == before && device_side.sent == sent && visit_and_call(1, one_byte, 1),
        "a frame half joined when the link ended does not join with what comes next on that link; a new visit there is answered");
  hang_up(1);

  uint32_t first = enter(0, 1), second = enter(1, 1);
  bool opened = settle(400) && !entering[0] && !entering[1];
  ask(0, first, "echo", some(0, 19));
  ask(1, second, "echo", some(2, 20));
  bool both = settle(400) && answered(0, PORTAL_OK, some(0, 19)) && answered(1, PORTAL_OK, some(2, 20));
  calls[0].index = calls[1].index = 0;
  closed = closes;
  told = visitor_closes;
  hang_up(1);
  check(first && second && opened && both && closes == closed + 2 && visitor_closes == told + 2,
        "two visits over one link: both are answered, and the end of the link closes both, on each side");

  first = enter(0, 1);
  second = enter(1, 2);
  opened = settle(400) && !entering[0] && !entering[1];
  unsigned switches = to_device.switches;
  visitor_side.copy = 3; // what goes on link 1 also goes on link 3
  ask(0, first, "echo", some(0, 200));
  ask(1, second, "echo", some(5, 200));
  both = settle(400) && answered(0, PORTAL_OK, some(0, 200)) && answered(1, PORTAL_OK, some(5, 200));
  visitor_side.copy = 0;
  calls[0].index = calls[1].index = 0;
  check(first && second && opened && both && to_device.switches > switches + 20,
        "two links whose packets arrive mixed (%u times the link changed): each frame joins on its own link and is answered",
        to_device.switches - switches);
  check(both && none_on(3) && device_ble.links[0] != 3 && device_ble.links[1] != 3,
        "the packets of a third link, with both places taken: dropped, and the two links answered as before");
  hang_up(1);
  hang_up(2);
  clear(&to_device, 3);

  device_side.who[1] = 7;
  device_side.who[2] = 8;
  bool told_who = visit_and_call(2, one_byte, 1) && last_open.who == 8;
  visit = visit_and_call(1, one_byte, 1);
  check(told_who && visit && last_open.who == 7,
        "the sender that the stack reports for a packet is the one that the core gets with the frame: 8 on link 2, and 7 on link 1");
  hang_up(2);

  // The visitor's next frame arrives on link 2 instead of link 1: from 8, and in the second round from nobody that the
  // stack identified.
  bool own_only = true;
  for (size_t i = 0; i < 2; i++) {
    device_side.who[2] = i ? 0 : 8;
    ask(0, visit, "echo", some(0, 100));
    ether_step(visitor_ether, now, 1000);
    own_only = own_only && to_device.count;
    for (size_t at = 0; at < to_device.count; at++) to_device.packets[at].link = 2;
    before = served;
    sent = device_side.sent;
    device_reads();
    own_only = own_only && served == before && device_side.sent == sent;
    portal_call(&device, last_open.ref.connection, "@describe", PORTAL_NONE);
    device_rests(); // the host's next frame for the connection
    own_only = own_only && to_visitor.count;
    for (size_t at = 0; at < to_visitor.count; at++) own_only = own_only && to_visitor.packets[at].link == 1;
    own_only = settle(400) && answered(0, PORTAL_OK, some(0, 100)) && served == before + 1 && own_only;
  }
  calls[0].index = 0;
  check(own_only, "a frame of the visit of 7 that arrives on link 2, from 8 or from nobody identified: dropped, the host still sends to "
                  "link 1, and a call from there is answered");
  hang_up(1);
  hang_up(2);

  // The frame that calls `@enter`, in packets of 8 bytes. In each round, a different packet has another sender.
  visitor_side.room = 8;
  bool dropped_mixed = true;
  size_t packets = 1;
  for (size_t other = 0; other < packets; other++) {
    enter(0, 1);
    ether_step(visitor_ether, now, 1000);
    packets = to_device.count;
    sent = device_side.sent;
    for (size_t i = 0; i < packets; i++) {
      device_side.who[1] = i == other ? 8 : 7;
      device_moves();
    }
    dropped_mixed = dropped_mixed && none_on(1) && device_side.sent == sent;
    device_side.who[1] = 7;
    for (int seconds = 0; seconds < 2 && !to_device.count; seconds++) { // until the frame is resent, once
      now += 1000;
      ether_step(visitor_ether, now, 1000);
    }
    device_reads();
    dropped_mixed = dropped_mixed && !none_on(1) && settle(0);
    hang_up(1);
  }
  visitor_side.room = 20;
  device_side.who[1] = 0;
  check(packets > 2 && dropped_mixed,
        "a frame of %zu packets, with another sender for any one of them: dropped, and the next whole frame on the link is answered", packets);

  portal_expose(&device, "fan", "a fan", PORTAL_ACTIONS(lamp_actions), NULL);
  bool counted = device_ble.listened == 2;
  portal_unexpose(&device, "fan");
  counted = counted && device_ble.listened == 1;
  check(counted && visit_and_call(1, one_byte, 1), "two names exposed and one taken back: one is listened for, and the ether still hands on");
  hang_up(1);

  visit = visit_and_call(1, NULL, 0);
  ask(0, visit, "echo", some(0, 100)); // 8 packets at room 20
  ether_step(visitor_ether, now, 1000);
  for (int i = 0; i < 3; i++) device_moves(); // three of them arrive
  rest = to_device;
  clear(&to_device, 1);
  portal_unexpose(&device, "lamp"); // nothing is listened for
  portal_expose(&device, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
  before = served;
  sent = device_side.sent;
  to_device = rest; // the rest of that frame
  device_reads();
  calls[0].index = 0;
  check(visit && served == before && device_side.sent == sent,
        "a frame half joined when nothing was listened for any more is forgotten: what comes next on that link does not join it");
  hang_up(1);

  portal_unexpose(&device, "lamp");
  bool after = unheard();
  portal_expose(&device, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
  check(after && visit_and_call(1, one_byte, 1),
        "after unexpose nothing is listened for: what arrives is dropped and nothing is handed on; after expose again a new visit is answered");
  hang_up(1);
  return verdict("the BLE ether end to end");
}
