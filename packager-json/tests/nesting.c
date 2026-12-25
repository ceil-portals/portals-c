// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests payloads that are arrays or maps inside each other. A payload comes from the other side, so it can have as many
// levels as fit in a frame, and a function that called itself for each level would use up the stack.
//
//   - A payload of 1 MB with as many levels as fit in it, which is longer than any frame of the ethers in this
//     repository: portal_cbor_unpack reads its frame, and the four functions of the packager return false.
//   - 64 levels convert in both directions, and 65 do not. In a frame as text, an entry with a payload of 65 levels can be
//     read, and its payload cannot.
//   - Text of 128 levels is JSON, and text of 129 is not. A frame has 3 levels around the payload.
//
// It prints the checks that fail and one line with the result, and exits with 1 if any check fails.
#include "portals_json.h"
#include <stdio.h>
#include <stdlib.h>

enum { SIZE = 1 << 20, ROOM = SIZE + 256 };
static uint8_t value_room[ROOM], text_room[ROOM], entry_room[ROOM], frame_room[ROOM], frame_text_room[ROOM];
static int checks, failed;

static void check(bool maps, const char *name, bool ok) {
  checks++;
  failed += !ok;
  if (!ok) printf("  FAIL  %s: %s\n", maps ? "maps" : "arrays", name);
}

// Each map has one pair, whose key is the empty string.
static portal_bytes nested_value(bool maps, size_t levels) {
  portal_writer w = PORTAL_WRITER(value_room);
  for (size_t i = 1; i < levels; i++) {
    portal_write(&w, maps ? PORTAL_MAP : PORTAL_LIST, 1);
    if (maps) portal_write(&w, PORTAL_TEXT, 0);
  }
  portal_write(&w, maps ? PORTAL_MAP : PORTAL_LIST, 0);
  return portal_written(&w);
}

static portal_bytes nested_text(bool maps, size_t levels) {
  portal_writer w = PORTAL_WRITER(text_room);
  for (size_t i = 1; i < levels; i++) portal_write_packed(&w, portal_bytes_of(maps ? "{\"\":" : "["));
  portal_write_packed(&w, portal_bytes_of(maps ? "{}" : "[]"));
  for (size_t i = 1; i < levels; i++) portal_write_packed(&w, portal_bytes_of(maps ? "}" : "]"));
  return portal_written(&w);
}

// Returns whether portal_cbor_unpack reads the frame of a call with this payload.
static bool unpacks(portal_bytes frame, portal_bytes payload) {
  portal_reader r = portal_reader_of(frame);
  portal_piece piece = { 0 };
  return portal_cbor_unpack(&r, &piece, NULL) && portal_cbor_unpack(&r, &piece, NULL) && piece.whole && piece.body.length == payload.length;
}

// The frame of a call with a payload, as bytes and as text.
static portal_bytes frame_of(portal_bytes payload) {
  portal_writer entry = PORTAL_WRITER(entry_room), w = PORTAL_WRITER(frame_room);
  portal_piece call = { .kind = PORTAL_PIECE_CALL, .index = 1, .name = portal_bytes_of("read"), .body = payload };
  portal_piece head = { .kind = PORTAL_PIECE_HEAD, .from = portal_bytes_of("a1"), .to = portal_bytes_of("sensor"), .count = 1 };
  portal_cbor_pack(&entry, &call, NULL);
  portal_cbor_pack(&w, &head, NULL);
  portal_write_bytes(&w, PORTAL_BYTES, portal_written(&entry));
  return portal_written(&w);
}
static portal_bytes text_frame_of(portal_bytes payload) {
  portal_writer w = PORTAL_WRITER(frame_text_room);
  portal_write_packed(&w, portal_bytes_of("{\"from\":\"a1\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"read\",\"payload\":"));
  portal_write_packed(&w, payload);
  portal_write_packed(&w, portal_bytes_of("}]}"));
  return portal_written(&w);
}

// Converts, and returns whether the result is `expected`, or whether there is none if `expected` is PORTAL_NONE.
static bool gives(bool (*convert)(portal_bytes from, portal_writer *into), portal_bytes from, portal_bytes expected) {
  static uint8_t room[1024];
  portal_writer w = PORTAL_WRITER(room);
  bool converted = convert(from, &w);
  return expected.at ? converted && w.length == expected.length && !memcmp(room, expected.at, w.length) : !converted;
}

// Returns whether a frame as text with this payload converts to a frame. `only_payload_unreadable` is then whether its
// entry can be read, and the payload in it cannot.
static bool reads_text(portal_bytes payload, bool *only_payload_unreadable) {
  static uint8_t room[1024];
  portal_writer w = PORTAL_WRITER(room);
  portal_piece piece = { 0 };
  bool converted = portal_json_to_frame(text_frame_of(payload), &w);
  portal_reader r = portal_reader_of(portal_written(&w));
  *only_payload_unreadable = converted && portal_cbor_unpack(&r, &piece, NULL) && portal_cbor_unpack(&r, &piece, NULL) && piece.whole &&
                             piece.body.length == 1 && gives(portal_value_to_json, piece.body, PORTAL_NONE);
  return converted;
}

int main(void) {
  for (int maps = 0; maps < 2; maps++) {
    bool only_payload;
    portal_bytes value = nested_value(maps, maps ? SIZE / 2 : SIZE), text = nested_text(maps, maps ? SIZE / 5 : SIZE / 2);
    check(maps, "portal_cbor_unpack reads a frame with the deepest payload", value.length >= SIZE - 1 && unpacks(frame_of(value), value));
    check(maps, "portal_frame_to_json and portal_value_to_json return false for the deepest payload",
          gives(portal_frame_to_json, frame_of(value), PORTAL_NONE) && gives(portal_value_to_json, value, PORTAL_NONE));
    check(maps, "portal_json_to_frame and portal_json_to_value return false for the deepest payload",
          text.length >= SIZE - 4 && !reads_text(text, &only_payload) && gives(portal_json_to_value, text, PORTAL_NONE));

    value = nested_value(maps, 64), text = nested_text(maps, 64);
    check(maps, "64 levels convert in both directions",
          gives(portal_value_to_json, value, text) && gives(portal_json_to_value, text, value) && gives(portal_frame_to_json, frame_of(value), text_frame_of(text)) &&
            gives(portal_json_to_frame, text_frame_of(text), frame_of(value)));
    value = nested_value(maps, 65), text = nested_text(maps, 65);
    check(maps, "65 levels do not convert, and in a frame as text, their entry can be read and only their payload cannot",
          gives(portal_value_to_json, value, PORTAL_NONE) && gives(portal_json_to_value, text, PORTAL_NONE) &&
            gives(portal_frame_to_json, frame_of(value), PORTAL_NONE) && reads_text(text, &only_payload) && only_payload);
    check(maps, "a frame as text has at most 128 levels, of which 125 are the payload's",
          reads_text(nested_text(maps, 125), &only_payload) && only_payload && !reads_text(nested_text(maps, 126), &only_payload));
  }
  printf("c, nested payloads: %s, %d checks\n", failed ? "FAIL" : "PASS", checks);
  return failed ? 1 : 0;
}
