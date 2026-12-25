// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The fuzz tests of the JSON packager, one for each of its four functions. fuzz.h, in ../../core/tests, makes the
// inputs: the two functions that read text get each test case as JSON text, and the two that read bytes get its frame,
// which is also a CBOR value.
//
// Whatever the input is, a function returns false, or writes a result that the function for the other direction reads.
// The result is within the bound of portals_json.h, and does not depend on the capacity of the writer.
#include "portals_json.h"
#include "fuzz.h"

typedef struct {
  bool (*convert)(portal_bytes from, portal_writer *into);
  bool (*back)(portal_bytes from, portal_writer *into); // the function for the other direction
  size_t bound;                                         // the most bytes of a result for each byte of the input
} conversion;

// Writes the text of a test case. The packager writes none for a frame of another version, so this writes it, with the
// key `v` and the two ids.
static bool as_text(portal_bytes frame, portal_writer *text) {
  portal_reader r = portal_reader_of(frame);
  portal_piece piece = { 0 };
  if (!portal_cbor_unpack(&r, &piece, NULL) || piece.kind != PORTAL_PIECE_OTHER_VERSION) return portal_frame_to_json(frame, text);
  portal_write_packed(text, portal_bytes_of("{\"v\":2,\"from\":\"")), portal_write_packed(text, piece.from);
  portal_write_packed(text, portal_bytes_of("\",\"to\":\"")), portal_write_packed(text, piece.to);
  portal_write_packed(text, portal_bytes_of("\"}"));
  return true;
}

static bool converts(portal_bytes from, const void *context) {
  static uint8_t rooms[2][1 << 20];
  const conversion *c = context;
  portal_writer counted = { NULL, 0, 0 }, other = PORTAL_WRITER(rooms[0]), again = PORTAL_WRITER(rooms[1]);
  bool converted = c->convert(from, &counted);
  uint8_t *bytes = NULL;
  for (size_t part = 2; part; part--) { // into half of the room that the result needs, then into exactly that room
    portal_writer w = { NULL, counted.length / part, 0 };
    free(bytes);
    w.bytes = bytes = malloc(w.capacity ? w.capacity : 1);
    must(bytes && c->convert(from, &w) == converted && w.length == counted.length, "a result does not depend on the capacity of its writer");
  }
  must(!converted || counted.length <= c->bound * from.length, "a result is within the bound of portals_json.h");
  if (converted && c->convert == portal_json_to_frame) { // a part that cannot be read, or a payload that cannot be converted, stays one, so the frame may have no text
    portal_reader r = { bytes, bytes + counted.length };
    portal_piece piece = { 0 };
    must(portal_cbor_unpack(&r, &piece, NULL), "the bytes converted from the text of a frame are a frame");
    bool whole = piece.whole || piece.kind == PORTAL_PIECE_OTHER_VERSION; // which is converted to its ids, and nothing else
    while (portal_cbor_unpack(&r, &piece, NULL)) {
      portal_writer text = { NULL, 0, 0 };
      must(!piece.whole || piece.code || !piece.body.at || portal_value_to_json(piece.body, &text) || (piece.body.length == 1 && *piece.body.at == 0xff),
           "the payload of an entry that can be read is a value, or FF if it cannot be converted");
    }
    must(!whole || (r.at && r.at == r.end && !piece.count), "a frame converted from text contains every entry that its head states, and nothing after them");
  } else if (converted) {
    must(c->back((portal_bytes){ bytes, counted.length }, &other), "a result converts back");
    if (c->convert(portal_written(&other), &again)) // false for a call with an empty name, which cannot be read as text
      must(again.length == counted.length && !memcmp(rooms[1], bytes, again.length), "a result that converts back, and then again, is the same");
    else must(c->convert == portal_frame_to_json, "a value that converts back converts again");
  }
  free(bytes);
  return converted;
}

const reader readers[] = {
  { "portal_json_to_frame", converts, &(const conversion){ portal_json_to_frame, portal_frame_to_json, PORTAL_JSON_FRAME_SIZE(1) }, as_text, NULL },
  { "portal_json_to_value", converts, &(const conversion){ portal_json_to_value, portal_value_to_json, PORTAL_JSON_FRAME_SIZE(1) }, portal_frame_to_json, NULL },
  { "portal_frame_to_json", converts, &(const conversion){ portal_frame_to_json, portal_json_to_frame, PORTAL_JSON_TEXT_SIZE(1) }, NULL, NULL },
  { "portal_value_to_json", converts, &(const conversion){ portal_value_to_json, portal_json_to_value, PORTAL_JSON_TEXT_SIZE(1) }, NULL, NULL },
  { NULL, NULL, NULL, NULL, NULL },
};
