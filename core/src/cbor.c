// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The binary packager: the frames written as CBOR lists in a fixed order. It is the only part of the
// library that knows the layout. It reads a frame in place, where it arrived, one piece at a time, and
// copies nothing out of it.
//
// THE WIRE
//
// The first item identifies the kind of frame.
//
//   A connection frame         [0, from, to, sync, [entry, ...]]
//   The connection has ended   [3, from, to, code, message?]
//   A frame of another version [any other number, from, to, ...]
//
//   An entry that calls        [index, name, payload?]
//   An entry that replies      [index, reply, code, body?]
//
//   - Ids, names and messages are text strings. An id is 1 to 36 visible ASCII characters, each a single
//     byte from ! to ~ (portal_is_id). Indexes, sync and codes are unsigned integers up to 4294967295.
//   - A code of 0 means a value, and its body is the payload. Any other code is an error (1 denied,
//     2 unknown, 3 failed, 4 gone, 5 timeout), and its body is the message, as a text string. A code
//     above 5 is read as failed, and so is a code of 0, or a missing code, in the ended frame. A reply
//     with code 0 and no body carries nothing, like the reply to `@enter`.
//   - A payload is any CBOR value, wrapped in a byte string. Each entry is wrapped in a byte string
//     too. So every part states its length in bytes: skipping one is a single jump, and the packager
//     never reads inside a payload.
//   - A call's second item is a text string and a reply's is a number. That is how the two are told
//     apart.
//   - Items after the ones listed here are ignored, in a frame and in an entry.
//   - Nothing after the ids of a frame of another version is read.
//   - Bytes that are not a list starting with an unsigned integer, with a `from` and a `to` that are valid
//     ids, produce no piece.
//
// How a connection begins. The visitor makes its own id, and the host counts from a random index:
//
//   -> [0, "3a1a...", "sensor", 0,     [<[1, "@enter"]>]]
//   <- [0, "sensor", "3a1a...", 1,     [<[40961, 1, 0]>]]
//   -> [0, "3a1a...", "sensor", 40961, [<[2, "read"]>]]
//   <- [0, "sensor", "3a1a...", 2,     [<[40962, 2, 0, <{"celsius": 21}>]>]]
//
// THE PIECES
//
// When unpacking, the head produces PORTAL_PIECE_HEAD, PORTAL_PIECE_ENDED or PORTAL_PIECE_OTHER_VERSION, with the
// number of entries in its `count`. Each entry produces PORTAL_PIECE_CALL or PORTAL_PIECE_REPLY, read over the head's
// piece, and leaves in `count` the number of entries after it. So items after the entries are never read as entries, and
// an entry that the bytes of the frame do not contain is an entry that cannot be read. An entry whose index can be read
// produces a piece with that index, however broken the rest of it is.
// When packing, an entry of this side is packed bare, and PORTAL_PIECE_PACKED wraps it as it joins a frame. The
// list of entries states its length in its head, so PORTAL_PIECE_FOOT adds nothing.

#include "portals.h"

enum { CONNECTION = 0, ENDED = 3 }; // a frame's first item states its kind. Any other number is that of another version

// In this layout, 36 bytes are the smallest frame with which a core can accept one visitor under a name of one
// byte, when the visitor's id is 16 bytes, like the ids this library makes, and 14 bytes are the smallest queue
// that holds every reply with no body. This line fails to compile below them.
typedef char smallest[PORTAL_FRAME_SIZE >= 36 && PORTAL_QUEUE_SIZE >= 14 ? 1 : -1];

// ───────────────────────────────── values ────────────────────────────────────

static uint32_t fail(portal_reader *r) {
  r->at = r->end = NULL;
  return 0;
}

static size_t head_size(uint32_t number) {
  return number < 24 ? 1 : number < 0x100 ? 2 : number < 0x10000 ? 3 : 5;
}

uint32_t portal_read(portal_reader *r, uint8_t type) {
  if (!r->at || r->at == r->end || *r->at >> 5 != type) return fail(r);
  uint8_t info = *r->at++ & 31;
  if (info < 24) return info;
  size_t more = (size_t)1 << (info - 24); // 1, 2 or 4 bytes follow
  if (info > 26 || (size_t)(r->end - r->at) < more) return fail(r);
  uint32_t number = 0;
  while (more--) number = number << 8 | *r->at++;
  return number;
}

portal_bytes portal_read_bytes(portal_reader *r, uint8_t type) {
  uint32_t length = portal_read(r, type);
  if (!r->at || (size_t)(r->end - r->at) < length) {
    fail(r);
    return PORTAL_NONE;
  }
  portal_bytes bytes = { r->at, length };
  r->at += length;
  return bytes;
}

int32_t portal_read_int(portal_reader *r) {
  bool negative = r->at && r->at != r->end && *r->at >> 5 == PORTAL_NEGATIVE;
  uint32_t number = portal_read(r, negative ? PORTAL_NEGATIVE : PORTAL_UINT);
  if (number > INT32_MAX) return (int32_t)fail(r); // 2147483648 and above, or -2147483649 and below
  return negative ? -1 - (int32_t)number : (int32_t)number;
}

bool portal_read_bool(portal_reader *r) {
  if (!r->at || r->at == r->end || (*r->at != 0xf4 && *r->at != 0xf5)) {
    fail(r);
    return false;
  }
  return *r->at++ == 0xf5;
}

static void put(portal_writer *w, const void *bytes, size_t length) {
  if (length && w->length + length <= w->capacity) memcpy(w->bytes + w->length, bytes, length);
  w->length += length;
}

void portal_write(portal_writer *w, uint8_t type, uint32_t number) {
  size_t size = head_size(number);
  uint8_t head[5] = { (uint8_t)((uint32_t)type << 5 | (size == 1 ? number : size == 2 ? 24 : size == 3 ? 25 : 26)) };
  for (size_t i = 1; i < size; i++) head[i] = (uint8_t)(number >> 8 * (size - 1 - i));
  put(w, head, size);
}

void portal_write_bytes(portal_writer *w, uint8_t type, portal_bytes bytes) {
  portal_write(w, type, (uint32_t)bytes.length);
  put(w, bytes.at, bytes.length);
}

void portal_write_packed(portal_writer *w, portal_bytes value) {
  put(w, value.at, value.length);
}

portal_bytes portal_written(const portal_writer *w) {
  return w->length <= w->capacity ? (portal_bytes){ w->bytes, w->length } : PORTAL_NONE;
}

// ───────────────────────────────── pieces ────────────────────────────────────

bool portal_cbor_unpack(portal_reader *r, portal_piece *p, portals_core *core) {
  (void)core;
  if (!p->kind) { // [0, from, to, sync, [entry, ...]], [3, from, to, code, message?] or [any other number, from, to, ...]
    uint32_t items = portal_read(r, PORTAL_LIST), which = portal_read(r, PORTAL_UINT);
    p->from = portal_read_bytes(r, PORTAL_TEXT);
    p->to = portal_read_bytes(r, PORTAL_TEXT);
    if (!r->at || items < 3 || !portal_is_id(p->from) || !portal_is_id(p->to)) return false;
    if (which != CONNECTION && which != ENDED) {
      p->kind = PORTAL_PIECE_OTHER_VERSION;
      p->whole = false; // nothing after the ids is read
      p->count = 0;     // no entry follows
      return true;
    }
    if (which == ENDED) {
      p->kind = PORTAL_PIECE_ENDED;
      p->code = items > 3 ? portal_read(r, PORTAL_UINT) : 0;
      p->body = items > 4 ? portal_read_bytes(r, PORTAL_TEXT) : PORTAL_NONE;
      p->whole = r->at != NULL;
      p->count = 0; // no entry follows
      return true;
    }
    p->kind = PORTAL_PIECE_HEAD;
    p->sync = portal_read(r, PORTAL_UINT);
    p->count = portal_read(r, PORTAL_LIST);
    p->whole = r->at && items > 4;
    return true;
  }
  if (!r->at || !p->count) return false; // no entry is left, or the bytes cannot be read any further
  p->count--;
  portal_reader e = portal_reader_of(portal_read_bytes(r, PORTAL_BYTES));
  uint32_t items = portal_read(&e, PORTAL_LIST);
  p->index = items ? portal_read(&e, PORTAL_UINT) : 0;
  if (items < 2) fail(&e); // bytes after the last item of the list are not part of the entry
  bool calls = e.at && e.at < e.end && *e.at >> 5 == PORTAL_TEXT;
  p->kind = calls ? PORTAL_PIECE_CALL : PORTAL_PIECE_REPLY;
  p->name = calls ? portal_read_bytes(&e, PORTAL_TEXT) : PORTAL_NONE;
  p->reply = calls ? 0 : portal_read(&e, PORTAL_UINT);
  p->code = calls ? 0 : items > 2 ? portal_read(&e, PORTAL_UINT) : fail(&e);
  p->body = items > (calls ? 2u : 3u) ? portal_read_bytes(&e, calls || !p->code ? PORTAL_BYTES : PORTAL_TEXT) : PORTAL_NONE;
  p->whole = e.at != NULL;
  return true;
}

// Both kinds of frame start with [which, from, to, ...].
static void frame(portal_writer *w, uint32_t items, uint32_t which, const portal_piece *p) {
  portal_write(w, PORTAL_LIST, items);
  portal_write(w, PORTAL_UINT, which);
  portal_write_bytes(w, PORTAL_TEXT, p->from);
  portal_write_bytes(w, PORTAL_TEXT, p->to);
}

bool portal_cbor_pack(portal_writer *w, const portal_piece *p, portals_core *core) {
  (void)core;
  uint32_t more = p->body.at != NULL;
  switch (p->kind) {
  case PORTAL_PIECE_HEAD: // [0, from, to, sync, [: the entries follow
    frame(w, 5, CONNECTION, p);
    portal_write(w, PORTAL_UINT, p->sync);
    portal_write(w, PORTAL_LIST, p->count);
    break;
  case PORTAL_PIECE_ENDED: // [3, from, to, code, message?]
    frame(w, 4 + more, ENDED, p);
    portal_write(w, PORTAL_UINT, p->code);
    if (more) portal_write_bytes(w, PORTAL_TEXT, p->body);
    break;
  case PORTAL_PIECE_CALL: // [index, name, payload?]
    portal_write(w, PORTAL_LIST, 2 + more);
    portal_write(w, PORTAL_UINT, p->index);
    portal_write_bytes(w, PORTAL_TEXT, p->name);
    if (more) portal_write_bytes(w, PORTAL_BYTES, p->body);
    break;
  case PORTAL_PIECE_REPLY: // [index, reply, code, body?]
    portal_write(w, PORTAL_LIST, 3 + more);
    portal_write(w, PORTAL_UINT, p->index);
    portal_write(w, PORTAL_UINT, p->reply);
    portal_write(w, PORTAL_UINT, p->code);
    if (more) portal_write_bytes(w, p->code ? PORTAL_TEXT : PORTAL_BYTES, p->body);
    break;
  case PORTAL_PIECE_PACKED: // an entry joins its frame wrapped in a byte string
    portal_write_bytes(w, PORTAL_BYTES, p->body);
    break;
  default: // PORTAL_PIECE_FOOT
    break;
  }
  return w->length <= w->capacity;
}
