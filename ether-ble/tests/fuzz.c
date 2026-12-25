// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The fuzz test of ether_ble_join, which joins the packets that arrive into frames. fuzz.h, in ../../core/tests, makes
// the inputs. An input is a list of packets, each with its length in one byte in front of it. A test case is its frame,
// cut into packets of at most 20 bytes.
//
// WIRE.md defines when a frame is complete, and after each packet the test reads the list again to find that out: the
// packets since the latest one with place 0 have the places 0, 1, 2 and so on, each has at least one byte of the frame,
// together they fit in the receiver's buffer, and LAST is set in the latest one only.
#include "ether-ble.h"
#include "fuzz.h"

enum { CAPACITY = 64 }; // the largest frame that is accepted. Some of the test cases are longer

static bool cuts(portal_bytes frame, portal_writer *list) {
  ether_ble_cut cut = { 0, 0 };
  uint8_t packet[1 + 20];
  while ((packet[0] = (uint8_t)ether_ble_cut_next(&cut, frame.at, frame.length, packet + 1, 20)))
    portal_write_packed(list, (portal_bytes){ packet, 1u + packet[0] });
  return true;
}

// Returns the packet at a place in the list, which moves behind it. The last one is cut off where the list ends.
static portal_bytes packet_at(portal_bytes list, size_t *at) {
  size_t left = list.length - *at - 1, size = list.at[*at] < left ? list.at[*at] : left;
  portal_bytes packet = { list.at + *at + 1, size };
  *at += 1 + size;
  return packet;
}

static bool joins(portal_bytes list, const void *context) {
  uint8_t *frame = copy_of((portal_bytes){ (const uint8_t[CAPACITY]){ 0 }, CAPACITY });
  ether_ble_joined joined = { frame, CAPACITY, 0, 0, false };
  size_t first = list.length, frames_joined = 0; // where the latest packet with place 0 is
  (void)context;
  for (size_t at = 0; at < list.length;) {
    size_t start = at, length = 0, place = 0;
    portal_bytes packet = packet_at(list, &at);
    uint8_t *copy = copy_of(packet);
    if (packet.length && !(packet.at[0] & ETHER_BLE_PLACE)) first = start;
    bool complete = first <= start, whole = ether_ble_join(&joined, copy, packet.length);
    free(copy - 1);
    for (size_t i = first; complete && i < at; place++) {
      portal_bytes one = packet_at(list, &i);
      complete = one.length > 1 && one.length - 1 <= CAPACITY - length && (one.at[0] & ETHER_BLE_PLACE) == place && !(one.at[0] & ETHER_BLE_LAST) == (i < at);
      must(!complete || !whole || !memcmp(frame + length, one.at + 1, one.length - 1), "a frame is the bytes of its packets, in their order");
      length += one.length - 1;
    }
    must(whole == complete, "a frame is complete with its last packet, if each packet before it has arrived in order, and only then");
    must(!whole || joined.length == length, "the length of a frame is the number of its bytes");
    frames_joined += whole;
  }
  free(frame - 1);
  return frames_joined;
}

const reader readers[] = {
  { "ether_ble_join", joins, NULL, cuts, NULL },
  { NULL, NULL, NULL, NULL, NULL },
};
