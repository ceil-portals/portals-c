// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The Bluetooth LE ether: frames cut into packets and joined again, the four functions of an ether over the
// links of a stack, and the function that sets one up. ether-ble.h describes each function.
#include "ether-ble.h"

// The limits the code relies on: this line does not compile if one of them is broken.
typedef char ether_ble_limits[ETHER_BLE_MAX_LINKS >= 1 && ETHER_BLE_FRAME_SIZE >= 1 && ETHER_BLE_PACKET_SIZE >= 2 ? 1 : -1];

// ───────────────────────────────── packets ───────────────────────────────────

size_t ether_ble_cut_next(ether_ble_cut *cut, const uint8_t *frame, size_t length, uint8_t *packet, size_t room) {
  size_t left = length - cut->at;
  // The rest of the frame must fit in the places that are left, at this `room`.
  if (room < 2 || !left || (left - 1) / (room - 1) >= (size_t)ETHER_BLE_MAX_PACKETS - cut->place) return 0;
  size_t size = left < room - 1 ? left : room - 1;
  packet[0] = (uint8_t)(cut->place | (size == left ? ETHER_BLE_LAST : 0u));
  memcpy(packet + 1, frame + cut->at, size);
  cut->at += size;
  cut->place++;
  return size + 1;
}

bool ether_ble_join(ether_ble_joined *joined, const uint8_t *packet, size_t size) {
  if (size && !(packet[0] & ETHER_BLE_PLACE)) { // place 0 begins a frame, and drops one that was unfinished
    joined->length = 0;
    joined->place = 0;
    joined->open = true;
  }
  // A frame continues with a packet that has bytes, at the expected place, as long as it fits. Otherwise it is
  // dropped, and packets are skipped until the next place 0.
  joined->open = joined->open && size > 1 && (packet[0] & ETHER_BLE_PLACE) == joined->place &&
                 size - 1 <= joined->capacity - joined->length;
  if (!joined->open) return false;
  memcpy(joined->frame + joined->length, packet + 1, size - 1);
  joined->length += size - 1;
  joined->place++;
  joined->open = !(packet[0] & ETHER_BLE_LAST);
  return !joined->open;
}

// ───────────────────────────────── the ether ─────────────────────────────────
// A slot that a link takes again starts with nothing joined, so freeing it discards any partly joined frame there.

// Returns the slot of a link: its own, or else a free one, or ETHER_BLE_MAX_LINKS if there is neither or the link
// is 0.
static size_t place(const ether_ble *ble, uint32_t link) {
  size_t spare = ETHER_BLE_MAX_LINKS;
  for (size_t i = 0; link && i < ETHER_BLE_MAX_LINKS; i++) {
    if (ble->links[i] == link) return i;
    if (!ble->links[i] && spare == ETHER_BLE_MAX_LINKS) spare = i;
  }
  return spare;
}

void ether_ble_listen(ether *e, portal_bytes id, uint32_t link) {
  (void)id, (void)link;
  ((ether_ble *)e)->listened++;
}

void ether_ble_unlisten(ether *e, portal_bytes id, uint32_t link) {
  ether_ble *ble = (ether_ble *)e;
  (void)id, (void)link;
  if (ble->listened && !--ble->listened) memset(ble->links, 0, sizeof ble->links);
}

void ether_ble_send(ether *e, uint32_t link, const uint8_t *frame, size_t length) {
  ether_ble *ble = (ether_ble *)e;
  size_t room = ble->stack->room(ble, link), size;
  ether_ble_cut cut = { 0, 0 };
  if (room > ETHER_BLE_PACKET_SIZE) room = ETHER_BLE_PACKET_SIZE;
  do size = ether_ble_cut_next(&cut, frame, length, ble->packet, room);
  while (size && ble->stack->send(ble, link, ble->packet, size));
}

bool ether_ble_poll(ether *e, int32_t wait_ms) {
  ether_ble *ble = (ether_ble *)e;
  uint32_t link, who;
  const uint8_t *packet;
  size_t size;
  if (!ble->stack->receive(ble, &link, &who, &packet, &size, wait_ms) || !ble->listened) return false;
  size_t i = place(ble, link);
  if (!size) { // the end of the link
    if (i < ETHER_BLE_MAX_LINKS) ble->links[i] = 0;
    ether_ended(e, link, "the Bluetooth connection ended");
    return true;
  }
  if (i == ETHER_BLE_MAX_LINKS) return true; // no slot is free
  if (!ble->links[i]) {
    ble->links[i] = link;
    ble->joined[i] = (ether_ble_joined){ ble->frames[i], ETHER_BLE_FRAME_SIZE, 0, 0, false };
  }
  // A frame has one sender: a packet with another `who` drops the unfinished frame, and joins nothing unless it
  // begins the next one.
  if (ble->who[i] != who) ble->joined[i].open = false;
  ble->who[i] = who;
  if (ether_ble_join(&ble->joined[i], packet, size)) ether_receive(e, link, who, ble->frames[i], ble->joined[i].length);
  return true;
}

ether *ether_ble_init(ether_ble *ble, const ether_ble_stack *stack) {
  ble->base.listen = ether_ble_listen;
  ble->base.unlisten = ether_ble_unlisten;
  ble->base.send = ether_ble_send;
  ble->base.poll = ether_ble_poll;
  ble->stack = stack;
  return &ble->base;
}
