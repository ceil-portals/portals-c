// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The Bluetooth LE ether of the portals core: an ether of ether.h, for any Bluetooth stack. The wire is below:
// the service, and how a frame travels as packets.
//
// No Bluetooth stack is in here. A stack gives three functions: `room`, `send` and `receive`.
#ifndef ETHER_BLE_H
#define ETHER_BLE_H

#include "ether.h"

#ifdef __cplusplus
extern "C" {
#endif

// ───────────────────────────────── the wire ──────────────────────────────────

#define ETHER_BLE_SERVICE "7cbf0001-c9bd-463f-8789-e53d718f0ac1" // the primary service
#define ETHER_BLE_INPUT "7cbf0002-c9bd-463f-8789-e53d718f0ac1"   // the visitor writes packets to it
#define ETHER_BLE_OUTPUT "7cbf0003-c9bd-463f-8789-e53d718f0ac1"  // the device notifies packets from it

// The same three as the 16 bytes Bluetooth sends, the text's last byte first, as a list for an initialiser.
#define ETHER_BLE_SERVICE_BYTES 0xc1, 0x0a, 0x8f, 0x71, 0x3d, 0xe5, 0x89, 0x87, 0x3f, 0x46, 0xbd, 0xc9, 0x01, 0x00, 0xbf, 0x7c
#define ETHER_BLE_INPUT_BYTES 0xc1, 0x0a, 0x8f, 0x71, 0x3d, 0xe5, 0x89, 0x87, 0x3f, 0x46, 0xbd, 0xc9, 0x02, 0x00, 0xbf, 0x7c
#define ETHER_BLE_OUTPUT_BYTES 0xc1, 0x0a, 0x8f, 0x71, 0x3d, 0xe5, 0x89, 0x87, 0x3f, 0x46, 0xbd, 0xc9, 0x03, 0x00, 0xbf, 0x7c

#define ETHER_BLE_LAST 0x80u      // in a packet's first byte: the frame ends with this packet
#define ETHER_BLE_PLACE 0x7Fu     // the rest of that byte: the packet's place in its frame, from 0
#define ETHER_BLE_MAX_PACKETS 128 // the most packets a frame takes

// ───────────────────────────────── the limits ────────────────────────────────
// Override any of them with -D.

#ifndef ETHER_BLE_MAX_LINKS
#define ETHER_BLE_MAX_LINKS 1 // Bluetooth connections served at once
#endif
#ifndef ETHER_BLE_FRAME_SIZE
#define ETHER_BLE_FRAME_SIZE 512 // the largest frame taken from the other side
#endif
#ifndef ETHER_BLE_PACKET_SIZE
#define ETHER_BLE_PACKET_SIZE 244 // the largest packet sent
#endif

// ───────────────────────────────── packets ───────────────────────────────────
// Cutting a frame, and joining one. They touch only what they are handed.

typedef struct {
  size_t at;     // the bytes of the frame that have left
  uint8_t place; // the place of the next packet
} ether_ble_cut; // all zero before a frame's first packet

// Writes the frame's next packet, of at most `room` bytes. Returns its size. 0: the frame has left whole,
// `room` is under 2, or the frame needs more than 128 packets.
size_t ether_ble_cut_next(ether_ble_cut *cut, const uint8_t *frame, size_t length, uint8_t *packet, size_t room);

typedef struct {
  uint8_t *frame;          // where the frame is joined
  size_t capacity, length; // the largest frame taken, and the bytes joined
  uint8_t place;           // the place that is due
  bool open;               // a frame was begun and has not ended
} ether_ble_joined; // `frame` and `capacity` are set before use, and the rest is zero

// Takes one packet. True: it ended a frame, which is whole in `frame`, `length` bytes, until the next packet.
bool ether_ble_join(ether_ble_joined *joined, const uint8_t *packet, size_t size);

// ───────────────────────────────── the ether ─────────────────────────────────

typedef struct ether_ble ether_ble;

// What a Bluetooth stack gives. All three are called only from inside the ether's four functions. A link is
// the stack's number for one Bluetooth connection, and is never 0.
typedef struct {
  // The most bytes one packet may have on this link now: the ATT MTU less 3. 0: the link is not there.
  size_t (*room)(ether_ble *ble, uint32_t link);
  // Sends one packet on the link: a device notifies it from `output`, a visitor writes it to `input` without
  // response. False: it was not sent.
  bool (*send)(ether_ble *ble, uint32_t link, const uint8_t *packet, size_t size);
  // The next thing that arrived, waiting at most `wait_ms` for it: a packet on a link, or, with size 0, the
  // end of a link. The packet stays where it is until the next call. False: nothing came in that time.
  bool (*receive)(ether_ble *ble, uint32_t *link, const uint8_t **packet, size_t *size, int32_t wait_ms);
} ether_ble_stack;

struct ether_ble {
  ether base;                   // first: a BLE ether is an ether
  const ether_ble_stack *stack; // set by ether_ble_init
  void *context;                // the stack's own

  // The ether's own, all zero to start with.
  uint32_t listened;                            // the ids listened for
  uint32_t links[ETHER_BLE_MAX_LINKS];          // the link that holds each place. 0: the place is free
  ether_ble_joined joined[ETHER_BLE_MAX_LINKS]; // the frame being joined in each place
  uint8_t frames[ETHER_BLE_MAX_LINKS][ETHER_BLE_FRAME_SIZE];
  uint8_t packet[ETHER_BLE_PACKET_SIZE]; // the packet being sent
};

// The four functions of the ether.
//
// Listening is counted: a Bluetooth connection carries frames for this end alone, so an id and a link are not
// kept. When the count comes back to 0, every place is free again, and what was half joined there is forgotten.
void ether_ble_listen(ether *e, portal_bytes id, uint32_t link);
void ether_ble_unlisten(ether *e, portal_bytes id, uint32_t link);
// Asks `room` once, and cuts the frame into packets of that size, at most ETHER_BLE_PACKET_SIZE. Nothing is sent when
// the room is under 2, or when the frame would take more than 128 packets. When `send` answers false, the rest of
// the frame is given up: the core says it again later.
void ether_ble_send(ether *e, uint32_t link, const uint8_t *frame, size_t length);
// Asks the stack's `receive` once. A packet joins its link's frame: a link the ether does not know takes a free
// place, and with none free the packet is dropped. A frame that became whole goes to ether_receive. An end frees
// its link's place and goes to ether_ended. While nothing is listened for, what arrives is dropped, and it
// answers false. True: a packet or an end came.
bool ether_ble_poll(ether *e, int32_t wait_ms);

// Makes a BLE ether of one that is all zero: its functions and its stack. Returns it as an ether, to plug into
// a core. An ether_ble started with an initialiser would be stored in flash as well, nearly all zeros.
ether *ether_ble_init(ether_ble *ble, const ether_ble_stack *stack);

#ifdef __cplusplus
}
#endif

#endif
