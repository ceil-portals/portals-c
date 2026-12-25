// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The fuzz test of the stream ether, which finds the frames in the bytes that arrive. fuzz.h, in ../../core/tests, makes
// the inputs. An input is all the bytes of a stream, which arrive a few at a time before the stream closes. A test case
// is its frame, with its length in two bytes in front of it.
//
// The test reads the same bytes on its own, and checks that the ether passes on each frame that is not empty and fits in
// its buffer, whole and in order, and no other. The frames go through a core that exposes "sensor".
#include "ether-stream.h"
#include "fuzz.h"

enum { CAPACITY = 64 }; // the largest frame that is accepted. Some of the test cases are longer

static portal_bytes arriving; // the bytes of the stream
static size_t read_to, asked; // how many of them the ether has read, and how often it asked for more
static size_t next, passed;   // where the next frame begins, and the frames that the ether has passed on
static bool closed;

static bool with_length(portal_bytes frame, portal_writer *stream) {
  portal_write_packed(stream, (portal_bytes){ (const uint8_t[]){ (uint8_t)(frame.length >> 8), (uint8_t)frame.length }, 2 });
  portal_write_packed(stream, frame);
  return true;
}

// Moves `next` to the bytes of the next frame that the ether must pass on. Returns its length, or 0 if there is none.
static size_t next_frame(void) {
  while (next + 2 <= arriving.length) {
    size_t length = (size_t)arriving.at[next] << 8 | arriving.at[next + 1];
    next += 2;
    if (length > arriving.length - next) break; // the stream closes before the end of this frame
    if (length && length <= CAPACITY) return length;
    next += length;
  }
  next = arriving.length;
  return 0;
}

// The core first calls this for each frame with a piece that has nothing in it yet.
static bool unpack(portal_reader *from, portal_piece *piece, portals_core *core) {
  if (!piece->kind) {
    size_t length = next_frame();
    must(length && (size_t)(from->end - from->at) == length && !memcmp(from->at, arriving.at + next, length),
         "the frames that the ether passes on are those of the stream, whole and in order");
    next += length, passed++;
  }
  return portal_cbor_unpack(from, piece, core);
}

// Up to 9 bytes arrive at once, and every fifth time nothing does.
static int get(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms) {
  size_t left = arriving.length - read_to, count = 1 + asked % 9;
  (void)stream, (void)wait_ms;
  must(size, "the ether asks for at least one byte");
  memset(into, 0, size); // all of them belong to the ether, or a sanitizer reports it
  closed = !left;
  if (closed) return -1;
  if (asked++ % 5 == 4) return 0;
  if (count > size) count = size;
  if (count > left) count = left;
  memcpy(into, arriving.at + read_to, count);
  read_to += count;
  return (int)count;
}

static void put(ether_stream *stream, const uint8_t *bytes, size_t length) { (void)stream, (void)bytes, (void)length; }

static uint32_t random32(void) { return 40960; } // the host counts from 40961, like the host of the test cases

static portal_code read_celsius(const portal_event *call, portal_writer *answer, const void *context) {
  (void)call, (void)context;
  portal_write(answer, PORTAL_UINT, 21);
  return PORTAL_OK;
}

static bool polls(portal_bytes stream, const void *context) {
  static const portal_api api = { ETHER_MEMBERS, .allow = portal_anyone, .random = random32, .unpack = unpack, .pack = portal_cbor_pack,
                                  PORTAL_OPERATIONS };
  static const portal_action actions[] = { { "read", read_celsius } };
  static portals_core core;
  ether_stream end = { 0 };
  uint8_t *room = copy_of((portal_bytes){ (const uint8_t[CAPACITY]){ 0 }, CAPACITY });
  ether *e = ether_stream_init(&end, get, put, room, CAPACITY);
  (void)context;
  memset(&core, 0, sizeof core);
  arriving = stream, read_to = asked = next = passed = 0, closed = false;
  must(ether_plug(e, &core, &api) && portal_expose(&core, "sensor", "a sensor", PORTAL_ACTIONS(actions), NULL), "the core starts");
  for (size_t steps = 0; !closed; steps++) {
    must(steps <= 2 * stream.length + 1, "each poll reads something, or nothing has arrived");
    ether_step(e, 0, 0);
  }
  must(!next_frame(), "the ether passes on every frame that it accepts");
  must(!end.have, "nothing is kept of a frame that the end of the stream cuts off");
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) must(!core.connections[i].handle, "the end of the stream ends every connection");
  free(room - 1);
  return passed;
}

const reader readers[] = {
  { "ether_stream", polls, NULL, with_length, NULL },
  { NULL, NULL, NULL, NULL, NULL },
};
