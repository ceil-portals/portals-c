// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the packets: ether_ble_cut_next and ether_ble_join case by case, and the three UUIDs as 16 bytes. The
// same test cases make up the fixture conformance/packets.json, which the other end of the wire reads.
//
//   packets FILE   runs every test case, one line each, and checks that FILE is the fixture these cases
//                  generate. It exits with 1 if anything fails
//   packets json   prints the fixture, if every test case passes
#include "ether-ble.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static bool quiet; // the fixture is printed, and the lines are not
static int checks, failed;

static void check(bool ok, const char *format, ...) {
  va_list args;
  checks++;
  failed += !ok;
  if (quiet) return;
  va_start(args, format);
  printf("  %s  ", ok ? "ok  " : "FAIL");
  vprintf(format, args);
  printf("\n");
  va_end(args);
}

// ── the fixture, as it is generated ──────────────────────────────────────────

static char json[1 << 15];
static size_t json_length;

static void say(const char *format, ...) {
  va_list args;
  va_start(args, format);
  json_length += (size_t)vsnprintf(json + json_length, sizeof json - json_length, format, args);
  va_end(args);
  if (json_length >= sizeof json) exit(3); // the fixture is longer than this program holds
}
static void say_hex(const uint8_t *bytes, size_t length) {
  say("\"");
  for (size_t i = 0; i < length; i++) say("%02x", bytes[i]);
  say("\"");
}
static size_t unhex(const char *text, uint8_t *bytes) {
  size_t length = 0;
  for (unsigned byte; text[0] && text[1] && sscanf(text, "%2x", &byte) == 1; text += 2) bytes[length++] = (uint8_t)byte;
  return length;
}

// ── the test cases ───────────────────────────────────────────────────────────

// The frame is `length` bytes 00 01 02 ..., and is sent as `packets` packets, or 0 if it cannot be sent.
typedef struct {
  const char *name;
  size_t room, length, packets;
} cut_case;

static const cut_case cuts[] = {
  { "a frame of one byte", 20, 1, 1 },
  { "a frame that fills one packet", 20, 19, 1 },
  { "one byte more than a packet holds", 20, 20, 2 },
  { "many packets", 20, 100, 6 },
  { "exactly 128 packets", 2, 128, 128 },
  { "one packet more than 128", 2, 129, 0 },
  { "room 1", 1, 1, 0 },
  { "room 2", 2, 3, 3 },
  { "an empty frame", 20, 0, 0 },
  { "the room of an ATT MTU of 247", 244, 500, 3 },
};

// The packets that arrive, and the frames passed on, in hex. Each list ends with NULL.
typedef struct {
  const char *name;
  size_t capacity;
  const char *packets[8], *frames[4];
} join_case;

static const join_case joins[] = {
  { "in order", 64, { "00aa", "01bb", "82cc" }, { "aabbcc" } },
  { "a frame of one packet", 64, { "802a" }, { "2a" } },
  { "a lost first packet, then a whole frame", 64, { "01bb", "82cc", "80ee" }, { "ee" } },
  { "a lost middle packet, then a whole frame", 64, { "00aa", "02cc", "83dd", "80ee" }, { "ee" } },
  { "a lost last packet, then a whole frame", 64, { "00aa", "01bb", "80ee" }, { "ee" } },
  { "the same packet twice", 64, { "00aa", "01bb", "01bb", "82cc", "80ee" }, { "ee" } },
  { "the first packet twice", 64, { "00aa", "00aa", "81bb" }, { "aabb" } },
  { "place 0 in the middle of a frame", 64, { "00aa", "01bb", "00cc", "81dd" }, { "ccdd" } },
  { "a frame longer than the capacity, then a good one", 4, { "00aabbcc", "81ddee", "80ff" }, { "ff" } },
  { "a packet of one byte in the middle of a frame", 64, { "00aa", "01", "82cc", "80ee" }, { "ee" } },
  { "a frame of exactly the capacity", 4, { "00aabb", "81ccdd" }, { "aabbccdd" } },
  { "two frames, one after the other", 64, { "80aa", "00bb", "81cc" }, { "aa", "bbcc" } },
  { "a packet that is not due, after a whole frame", 64, { "80aa", "01bb", "80cc" }, { "aa", "cc" } },
};

#define COUNT(list) (sizeof list / sizeof *list)

// Cuts the frame, and joins its packets again. Each packet except the last fills the room, its first byte is
// its place, and only the last one has LAST.
static void try_cut(const cut_case *x) {
  uint8_t frame[512], packet[256], again[512];
  ether_ble_cut cut = { 0, 0 };
  ether_ble_joined joined = { again, sizeof again, 0, 0, false };
  size_t count = 0, size, whole = 0;
  bool shaped = true;
  for (size_t i = 0; i < x->length; i++) frame[i] = (uint8_t)i;
  say("    { \"name\": \"%s\", \"room\": %zu, \"frame\": ", x->name, x->room);
  say_hex(frame, x->length);
  say(", \"packets\": [");
  while (count <= ETHER_BLE_MAX_PACKETS && (size = ether_ble_cut_next(&cut, frame, x->length, packet, x->room))) {
    bool last = cut.at == x->length;
    shaped = shaped && (last ? size <= x->room : size == x->room) && packet[0] == (count | (last ? ETHER_BLE_LAST : 0));
    whole += ether_ble_join(&joined, packet, size);
    say(count++ ? ", " : "");
    say_hex(packet, size);
  }
  say("] }");
  bool again_whole = count ? whole == 1 && joined.length == x->length && !memcmp(again, frame, x->length) : !whole;
  check(count == x->packets && shaped && again_whole, "cut: %s: %zu byte%s at room %zu, %zu packet%s", x->name, x->length,
        x->length == 1 ? "" : "s", x->room, count, count == 1 ? "" : "s");
}

static void try_join(const join_case *x) {
  uint8_t room[64], packet[64], expected[64];
  ether_ble_joined joined = { room, x->capacity, 0, 0, false };
  size_t made = 0;
  bool right = true;
  say("    { \"name\": \"%s\", \"capacity\": %zu, \"packets\": [", x->name, x->capacity);
  for (size_t i = 0; x->packets[i]; i++) say("%s\"%s\"", i ? ", " : "", x->packets[i]);
  say("], \"frames\": [");
  for (size_t i = 0; x->packets[i]; i++) {
    if (!ether_ble_join(&joined, packet, unhex(x->packets[i], packet))) continue;
    right = right && made < 3 && x->frames[made] && joined.length == unhex(x->frames[made], expected) &&
            !memcmp(room, expected, joined.length);
    say(made++ ? ", " : "");
    say_hex(room, joined.length);
  }
  say("] }");
  check(right && !x->frames[made], "join: %s: %zu frame%s", x->name, made, made == 1 ? "" : "s");
}

// The 16 bytes are the string's 32 hex digits, the last byte first.
static bool is_text(const uint8_t *bytes, size_t size, const char *text) {
  char digits[33] = { 0 };
  uint8_t read[16];
  size_t count = 0;
  for (const char *at = text; *at && count < 32; at++)
    if (*at != '-') digits[count++] = *at;
  if (size != 16 || strlen(text) != 36 || unhex(digits, read) != 16) return false;
  for (size_t i = 0; i < 16; i++)
    if (bytes[i] != read[15 - i]) return false;
  return true;
}

static bool same_as(const char *path) {
  static char stored[sizeof json];
  FILE *file = fopen(path, "rb");
  size_t length = file ? fread(stored, 1, sizeof stored, file) : 0;
  if (file) fclose(file);
  return file && length == json_length && !memcmp(stored, json, length);
}

int main(int argc, char **argv) {
  static const uint8_t service[] = { ETHER_BLE_SERVICE_BYTES }, input[] = { ETHER_BLE_INPUT_BYTES },
                       output[] = { ETHER_BLE_OUTPUT_BYTES };
  if (argc != 2) return 3;
  quiet = !strcmp(argv[1], "json");
  check(is_text(service, sizeof service, ETHER_BLE_SERVICE), "ETHER_BLE_SERVICE_BYTES is %s, the last byte first", ETHER_BLE_SERVICE);
  check(is_text(input, sizeof input, ETHER_BLE_INPUT), "ETHER_BLE_INPUT_BYTES is %s, the last byte first", ETHER_BLE_INPUT);
  check(is_text(output, sizeof output, ETHER_BLE_OUTPUT), "ETHER_BLE_OUTPUT_BYTES is %s, the last byte first", ETHER_BLE_OUTPUT);
  say("{\n  \"cut\": [\n");
  for (size_t i = 0; i < COUNT(cuts); i++) {
    try_cut(&cuts[i]);
    say(i + 1 < COUNT(cuts) ? ",\n" : "\n");
  }
  say("  ],\n  \"join\": [\n");
  for (size_t i = 0; i < COUNT(joins); i++) {
    try_join(&joins[i]);
    say(i + 1 < COUNT(joins) ? ",\n" : "\n");
  }
  say("  ]\n}\n");
  if (quiet) {
    if (!failed) fwrite(json, 1, json_length, stdout);
    else fprintf(stderr, "%d of the %d checks of the packets are NOT right: `packets FILE` shows which\n", failed, checks);
    return failed ? 1 : 0;
  }
  bool stored = same_as(argv[1]);
  check(stored, "%s is the fixture these cases make%s", argv[1], stored ? "" : ": `make fixture` writes it again");
  if (failed) printf("%d of the %d checks of the packets are NOT right\n", failed, checks);
  else printf("all %d checks of the packets are right\n", checks);
  return failed ? 1 : 0;
}
