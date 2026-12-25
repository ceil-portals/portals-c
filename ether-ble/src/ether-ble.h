// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The Bluetooth LE ether of the portals core: an ether as described in ether.h, for any Bluetooth stack. The
// wire format is below: the service, and how a frame travels as packets.
//
// No Bluetooth stack is included here. A stack provides three functions: `room`, `send` and `receive`.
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

// The same three as the 16 bytes that Bluetooth sends, the string's last byte first, as a list for an initialiser.
#define ETHER_BLE_SERVICE_BYTES 0xc1, 0x0a, 0x8f, 0x71, 0x3d, 0xe5, 0x89, 0x87, 0x3f, 0x46, 0xbd, 0xc9, 0x01, 0x00, 0xbf, 0x7c
#define ETHER_BLE_INPUT_BYTES 0xc1, 0x0a, 0x8f, 0x71, 0x3d, 0xe5, 0x89, 0x87, 0x3f, 0x46, 0xbd, 0xc9, 0x02, 0x00, 0xbf, 0x7c
#define ETHER_BLE_OUTPUT_BYTES 0xc1, 0x0a, 0x8f, 0x71, 0x3d, 0xe5, 0x89, 0x87, 0x3f, 0x46, 0xbd, 0xc9, 0x03, 0x00, 0xbf, 0x7c

#define ETHER_BLE_LAST 0x80u      // in a packet's first byte: the frame ends with this packet
#define ETHER_BLE_PLACE 0x7Fu     // the rest of that byte: the packet's place in its frame, from 0
#define ETHER_BLE_MAX_PACKETS 128 // the maximum number of packets in a frame

// ───────────────────────────────── the limits ────────────────────────────────
// Override any of them with -D.

#ifndef ETHER_BLE_MAX_LINKS
#define ETHER_BLE_MAX_LINKS 1 // Bluetooth connections served at the same time
#endif
#ifndef ETHER_BLE_FRAME_SIZE
#define ETHER_BLE_FRAME_SIZE 512 // the largest frame accepted from the other side
#endif
#ifndef ETHER_BLE_PACKET_SIZE
#define ETHER_BLE_PACKET_SIZE 244 // the largest packet sent
#endif

// ───────────────────────────────── packets ───────────────────────────────────
// Cutting a frame into packets, and joining packets into a frame. They touch only what they are passed.

typedef struct {
  size_t at;     // the bytes of the frame already cut into packets
  uint8_t place; // the place of the next packet
} ether_ble_cut; // all zero before a frame's first packet

// Writes the frame's next packet, of at most `room` bytes. Returns its size, or 0 if the whole frame has already
// been cut, `room` is less than 2, or the frame needs more than 128 packets.
size_t ether_ble_cut_next(ether_ble_cut *cut, const uint8_t *frame, size_t length, uint8_t *packet, size_t room);

typedef struct {
  uint8_t *frame;          // where the frame is joined
  size_t capacity, length; // the largest frame accepted, and the bytes joined so far
  uint8_t place;           // the expected place of the next packet
  bool open;               // a frame has begun and has not ended
} ether_ble_joined; // `frame` and `capacity` must be set before use, and the rest must be zero

// Joins one packet. Returns true if it ended a frame, which is then complete in `frame`, `length` bytes long,
// until the next packet.
bool ether_ble_join(ether_ble_joined *joined, const uint8_t *packet, size_t size);

// ───────────────────────────────── the ether ─────────────────────────────────

typedef struct ether_ble ether_ble;

// What a Bluetooth stack provides. All three are called only from inside the ether's four functions. A link is
// the stack's number for one Bluetooth connection, and is never 0.
typedef struct {
  // Returns the current maximum packet size on this link, the ATT MTU minus 3, or 0 if the link does not exist.
  size_t (*room)(ether_ble *ble, uint32_t link);
  // Sends one packet on the link: a device notifies it from `output`, and a visitor writes it to `input`
  // without response. Returns false if it was not sent.
  bool (*send)(ether_ble *ble, uint32_t link, const uint8_t *packet, size_t size);
  // Gets the next item that arrived, waiting at most `wait_ms` for it: a packet on a link, or, with size 0, the
  // end of a link. The packet stays in place until the next call. Returns false if nothing arrived in that time.
  //
  // `who` is the identity of the packet's sender, as reported by the stack, or 0 if the stack identified nobody. The
  // stack assigns the number of an identified peer: it is never 0, it is the same for every packet of that peer, and
  // it is not a hash of an address or a key, because two peers can have the same hash. The ether does not interpret
  // it, and does not read it for the end of a link.
  bool (*receive)(ether_ble *ble, uint32_t *link, uint32_t *who, const uint8_t **packet, size_t *size, int32_t wait_ms);
} ether_ble_stack;

struct ether_ble {
  ether base;                   // first: a BLE ether is an ether
  const ether_ble_stack *stack; // set by ether_ble_init
  void *context;                // the stack's own

  // The ether's own state, all zero at the start.
  uint32_t listened;                            // the number of ids listened for
  uint32_t links[ETHER_BLE_MAX_LINKS];          // the link in each slot, or 0 if the slot is free
  uint32_t who[ETHER_BLE_MAX_LINKS];            // the `who` of the latest packet in each slot
  ether_ble_joined joined[ETHER_BLE_MAX_LINKS]; // the frame being joined in each slot
  uint8_t frames[ETHER_BLE_MAX_LINKS][ETHER_BLE_FRAME_SIZE];
  uint8_t packet[ETHER_BLE_PACKET_SIZE]; // the packet being sent
};

// The four functions of the ether.
//
// Listening is counted: a Bluetooth connection carries frames only for this end, so ids and links are not
// stored. When the count returns to 0, every slot is free again, and any partly joined frame there is discarded.
void ether_ble_listen(ether *e, portal_bytes id, uint32_t link);
void ether_ble_unlisten(ether *e, portal_bytes id, uint32_t link);
// Calls `room` once, and cuts the frame into packets of that size, at most ETHER_BLE_PACKET_SIZE. Nothing is sent if
// that size is less than 2, or if the frame would take more than 128 packets. If `send` returns false, the rest of
// the frame is dropped: the core resends it later.
void ether_ble_send(ether *e, uint32_t link, const uint8_t *frame, size_t length);
// Calls the stack's `receive` once. A packet joins its link's frame: a link the ether does not know takes a free
// slot, and if none is free the packet is dropped. A frame that is complete goes to ether_receive, with the `who` of
// its packets. If they do not all have the same `who`, the frame is dropped. An end frees its link's slot and goes to
// ether_ended. While nothing is listened for, what arrives is dropped, and this returns false. Returns true if a
// packet or an end arrived.
bool ether_ble_poll(ether *e, int32_t wait_ms);

// Sets up a BLE ether that is all zero: its functions and its stack. Returns it as an ether, to plug into
// a core. An ether_ble with an initialiser would also be stored in flash, almost entirely zeros.
ether *ether_ble_init(ether_ble *ble, const ether_ble_stack *stack);

#ifdef __cplusplus
}
#endif

#endif
