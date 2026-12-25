// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the heads of the lists and maps that the packager writes from JSON text. A head states how many items follow it,
// and its length depends on that number: 1 byte up to 23 items, 2 up to 255, 3 up to 65535, and 5 above that.
//
// Each case is a value whose text and expected bytes are both built here, from the item count of each level. It is
// converted by portal_json_to_value, and by portal_json_to_frame as the payload of a call:
//
//   - into a buffer that the result fits exactly: the bytes are the expected ones;
//   - into a buffer one byte shorter: the function reports the same length, and writes nothing after the buffer;
//   - with a capacity of 0: the function reports the same length.
//
// It prints the checks that fail and one line with the result, and exits with 1 if any check fails.
#include "portals_json.h"
#include <stdio.h>

enum { ROOM = 1 << 20, AFTER = 16, UNTOUCHED = 0xAA, MOST_LEVELS = PORTAL_JSON_DEPTH };
enum { ARRAYS, OBJECTS, BOTH, SHAPES }; // BOTH alternates: an array, an object in it, an array in that
static uint8_t text_room[ROOM], value_room[ROOM], entry_room[ROOM], frame_room[ROOM], frame_text_room[ROOM], result_room[ROOM];
static int checks, failed;

static void check(int shape, const char *name, const char *what, bool ok) {
  static const char *const shapes[] = { "arrays", "objects", "arrays and objects" };
  checks++;
  failed += !ok;
  if (!ok) printf("  FAIL  %s, %s: %s\n", shapes[shape], name, what);
}

// ───────────────────────────────── the values ────────────────────────────────

// An item as text and as bytes.
typedef struct {
  const char *text;
  portal_bytes value;
} item;
#define ITEM(text, ...) ((item){ text, { (const uint8_t[]){ __VA_ARGS__ }, sizeof((const uint8_t[]){ __VA_ARGS__ }) } })

static bool is_object(int shape, size_t level) {
  return shape == OBJECTS || (shape == BOTH && level % 2);
}

// Writes `count` items of an array or an object, `each` for every one of them. In an object, each has the empty string as its key.
static void put_items(portal_writer *text, portal_writer *value, bool object, size_t count, bool first, item each, const char *space) {
  for (size_t i = 0; i < count; i++, first = false) {
    if (!first) portal_write_packed(text, portal_bytes_of(",")), portal_write_packed(text, portal_bytes_of(space));
    if (object) {
      portal_write_packed(text, portal_bytes_of("\"\"")), portal_write_packed(text, portal_bytes_of(space));
      portal_write_packed(text, portal_bytes_of(":")), portal_write_packed(text, portal_bytes_of(space));
      portal_write(value, PORTAL_TEXT, 0);
    }
    portal_write_packed(text, portal_bytes_of(each.text)), portal_write_packed(text, portal_bytes_of(space));
    portal_write_packed(value, each.value);
  }
}

// Builds a value with counts[i] items at level i. One item in the middle of each level is the next level, the others
// are 1, and every item of the innermost level is `leaf`. `space` is written around every bracket, comma and colon.
static void build(int shape, const size_t *counts, size_t levels, item leaf, const char *space, portal_bytes *as_text, portal_bytes *as_value) {
  portal_writer text = PORTAL_WRITER(text_room), value = PORTAL_WRITER(value_room);
  const item one = ITEM("1", 0x01), nothing = { "", { (const uint8_t *)"", 0 } };
  portal_write_packed(&text, portal_bytes_of(space));
  for (size_t i = 0; i < levels; i++) {
    bool object = is_object(shape, i), innermost = i + 1 == levels;
    portal_write_packed(&text, portal_bytes_of(object ? "{" : "[")), portal_write_packed(&text, portal_bytes_of(space));
    portal_write(&value, object ? PORTAL_MAP : PORTAL_LIST, (uint32_t)counts[i]);
    put_items(&text, &value, object, innermost ? counts[i] : counts[i] / 2, true, innermost ? leaf : one, space);
    if (!innermost) put_items(&text, &value, object, 1, counts[i] / 2 == 0, nothing, space); // the comma and the key of the next level
  }
  for (size_t i = levels; i--;) {
    bool object = is_object(shape, i);
    if (i + 1 < levels) put_items(&text, &value, object, counts[i] - counts[i] / 2 - 1, false, one, space);
    portal_write_packed(&text, portal_bytes_of(object ? "}" : "]")), portal_write_packed(&text, portal_bytes_of(space));
  }
  *as_text = portal_written(&text), *as_value = portal_written(&value);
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

// ───────────────────────────────── the checks ────────────────────────────────

typedef bool (*converter)(portal_bytes text, portal_writer *into);

// Converts into a buffer of `capacity` bytes, and returns whether the function reports the length of `expected` and
// writes nothing after the buffer.
static bool reports(converter convert, portal_bytes text, portal_bytes expected, size_t capacity) {
  portal_writer w = { result_room, capacity, 0 };
  memset(result_room, UNTOUCHED, capacity + AFTER);
  if (!convert(text, &w) || w.length != expected.length) return false;
  for (size_t i = 0; i < AFTER; i++)
    if (result_room[capacity + i] != UNTOUCHED) return false;
  return true;
}

static void check_conversion(int shape, const char *name, bool frame, converter convert, portal_bytes text, portal_bytes expected) {
  portal_writer counting = { NULL, 0, 0 };
  check(shape, name, frame ? "a frame in a buffer of its size" : "a value in a buffer of its size",
        reports(convert, text, expected, expected.length) && !memcmp(result_room, expected.at, expected.length));
  check(shape, name, frame ? "a frame in a buffer one byte too small" : "a value in a buffer one byte too small",
        reports(convert, text, expected, expected.length - 1));
  check(shape, name, frame ? "a frame with a capacity of 0" : "a value with a capacity of 0",
        convert(text, &counting) && counting.length == expected.length);
}

static void check_value(int shape, const char *name, const size_t *counts, size_t levels, item leaf, const char *space) {
  portal_bytes text, value;
  build(shape, counts, levels, leaf, space, &text, &value);
  // A result that filled a whole room would be cut, and the check would compare nothing.
  check(shape, name, "the case fits in the rooms of this test", text.length < ROOM - 256 && value.length < ROOM - 256);
  check_conversion(shape, name, false, portal_json_to_value, text, value);
  check_conversion(shape, name, true, portal_json_to_frame, text_frame_of(text), frame_of(value));
}

#define COUNTS(...) (const size_t[]){ __VA_ARGS__ }, sizeof((const size_t[]){ __VA_ARGS__ }) / sizeof(size_t)

int main(void) {
  static const char spaces[] = " \t\r\n ";
  const item one = ITEM("1", 0x01);
  // 24 items with a head of 2 bytes, and 23 items with a head of 1 byte.
  const item list_of_24 = ITEM("[1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1]", 0x98, 24, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1);
  const item list_of_23 = ITEM("[1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1]", 0x97, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1);
  size_t each_1[MOST_LEVELS], each_24[MOST_LEVELS];
  for (size_t i = 0; i < MOST_LEVELS; i++) each_1[i] = 1, each_24[i] = 24;

  for (int shape = 0; shape < SHAPES; shape++) {
    if (shape != BOTH) { // one level
      check_value(shape, "23 items", COUNTS(23), one, "");
      check_value(shape, "24 items", COUNTS(24), one, "");
      check_value(shape, "255 items", COUNTS(255), one, "");
      check_value(shape, "256 items", COUNTS(256), one, "");
      check_value(shape, "65535 items", COUNTS(65535), one, "");
      check_value(shape, "65536 items", COUNTS(65536), one, "");
      check_value(shape, "no items", COUNTS(0), one, "");
      check_value(shape, "no items, with whitespace", COUNTS(0), one, spaces);
      check_value(shape, "1 item, with whitespace", COUNTS(1), one, spaces);
      check_value(shape, "24 items, with whitespace", COUNTS(24), one, spaces);
      check_value(shape, "24 empty arrays with whitespace in them", COUNTS(24), ITEM("[ \n]", 0x80), spaces);
      check_value(shape, "24 empty objects with whitespace in them", COUNTS(24), ITEM("{\t }", 0xa0), spaces);
      check_value(shape, "strings that hold brackets and commas", COUNTS(24), ITEM("\"],}\\\"[\"", 0x65, ']', ',', '}', '"', '['), "");
      check_value(shape, "23 arrays of 24 items", COUNTS(23), list_of_24, "");
      check_value(shape, "24 arrays of 23 items", COUNTS(24), list_of_23, "");
      check_value(shape, "256 arrays of 24 items", COUNTS(256), list_of_24, "");
    }
    check_value(shape, "23 items in 24", COUNTS(24, 23), one, "");
    check_value(shape, "24 items in 23", COUNTS(23, 24), one, "");
    check_value(shape, "24 items in 24", COUNTS(24, 24), one, "");
    check_value(shape, "255 items in 256", COUNTS(256, 255), one, "");
    check_value(shape, "256 items in 24", COUNTS(24, 256), one, "");
    check_value(shape, "65535 items in 256", COUNTS(256, 65535), one, "");
    check_value(shape, "65536 items in 24", COUNTS(24, 65536), one, "");
    check_value(shape, "24 items in 65536", COUNTS(65536, 24), one, "");
    check_value(shape, "five levels, with heads of 2, 3, 1, 2 and 1 bytes", COUNTS(24, 256, 1, 255, 0), one, "");
    check_value(shape, "five levels, with whitespace", COUNTS(24, 256, 1, 255, 0), one, spaces);
    check_value(shape, "PORTAL_JSON_DEPTH levels with 1 item each", each_1, MOST_LEVELS, one, "");
    check_value(shape, "PORTAL_JSON_DEPTH levels with 24 items each", each_24, MOST_LEVELS, one, "");

    portal_bytes text, value;
    bool ok = true;
    build(shape, COUNTS(24, 25, 26), one, "", &text, &value);
    for (size_t capacity = 0; capacity < value.length; capacity++) ok = ok && reports(portal_json_to_value, text, value, capacity);
    check(shape, "three levels of 24 items or more", "a value in a buffer of every smaller size", ok);
  }
  printf("c, the heads of lists and maps: %s, %d checks\n", failed ? "FAIL" : "PASS", checks);
  return failed ? 1 : 0;
}
