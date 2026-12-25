// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the core against the paradigm's test cases, from the file named by its single argument: the paradigm's
// examples.txt. Each line of the file ends with a single line feed and holds at most 8,191 bytes, and lines that
// start with # and empty lines are skipped. The first remaining line is `frames 1`: the version of the frames,
// which must be the core's, PORTALS_FRAMES. Each line after it is one test case, `valid <hex> <name>`,
// `other <hex> <name>` or `drop <hex> <name>`.
//
// A valid case is a frame of version 1. Read the way an arrived frame is read, one piece at a time by the library's
// packager, and written back one piece at a time the way the core writes a frame, it produces the same bytes.
// An `other` case is a frame of another version: the packager produces a single piece for it, with its two ids.
// A drop case is bytes that are not a frame: the packager produces no piece for them, and when they are passed to a
// core as an arrived frame, they produce no event, and the core sends nothing, immediately or at its next flush.
//
// Each test case is reported on one line. This test exits with 1 if a test case fails or there are none, and it
// exits with 1 before any test case runs if the file cannot be read, is not in that format, or holds frames of
// another version.
#include "portals.h"
#include <stdio.h>
#include <stdlib.h>

static int checks, failed;
static void check(bool ok, const char *kind, const char *name, size_t size) {
  checks++;
  failed += !ok;
  printf("  %s  %s %.*s\n", ok ? "ok  " : "FAIL", kind, (int)size, name);
}

// ── the core of the drop cases ───────────────────────────────────────────────

static int sent; // frames the core passed to its ether

static void count(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  (void)link, (void)frame, (void)length, (void)core;
  sent++;
}

static uint32_t random32(void) { // never called: this core begins no connection
  return 4;
}

// It exposes "sensor", to which most of the cases are addressed, and accepts nobody: it responds with the ended frame
// to every connection frame that reaches it, and to a frame of another version for "sensor". The other two kinds of
// case use only its packager.
static const portal_api api = { .etherSend = count, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                .random = random32, PORTAL_CBOR, PORTAL_OPERATIONS };
static portals_core core = { .api = &api };

// ── the three kinds of case ──────────────────────────────────────────────────

// Reads a frame the way an arrived frame is read, and writes it back the way the core writes one: the head, then
// each entry packed bare and wrapped as it joins the frame, then the foot. Returns true if every piece was read in
// full, the number of entries matches the head, and the bytes written are the bytes read. `room` and `entry` hold
// as many bytes as the frame.
static bool written_again(portal_bytes frame, uint8_t *room, uint8_t *entry) {
  portal_writer out = { room, frame.length, 0 };
  portal_arrival arrival = portal_arrive(1, 0, frame.at, frame.length);
  uint8_t kind = 0;
  uint32_t entries = 0, head_count = 0;
  bool whole = true;
  while (core.api->unpack(&arrival.frame, &arrival.piece, &core)) {
    portal_piece piece = arrival.piece;
    whole = whole && piece.whole;
    if (!kind) { // the head of a connection frame, or the ended frame
      kind = piece.kind, head_count = piece.count;
      core.api->pack(&out, &piece, &core);
      continue;
    }
    portal_writer bare = { entry, frame.length, 0 };
    core.api->pack(&bare, &piece, &core);
    portal_piece packed = { .kind = PORTAL_PIECE_PACKED, .count = entries++, .body = portal_written(&bare) };
    core.api->pack(&out, &packed, &core);
  }
  portal_piece foot = { .kind = PORTAL_PIECE_FOOT };
  core.api->pack(&out, &foot, &core);
  portal_bytes written = portal_written(&out);
  return kind && whole && (kind == PORTAL_PIECE_ENDED || entries == head_count) && written.length == frame.length &&
         !memcmp(written.at, frame.at, frame.length);
}

// Returns true if the packager reads a frame as one of another version, with the ids that are its second and third
// items, and reads nothing after them.
static bool of_another_version(portal_bytes frame) {
  portal_reader r = portal_reader_of(frame);
  portal_read(&r, PORTAL_LIST), portal_read(&r, PORTAL_UINT);
  portal_bytes from = portal_read_bytes(&r, PORTAL_TEXT), to = portal_read_bytes(&r, PORTAL_TEXT);
  portal_arrival arrival = portal_arrive(1, 0, frame.at, frame.length);
  const portal_piece *piece = &arrival.piece;
  return core.api->unpack(&arrival.frame, &arrival.piece, &core) && piece->kind == PORTAL_PIECE_OTHER_VERSION && !piece->whole &&
         from.length && piece->from.at == from.at && piece->from.length == from.length && to.length && piece->to.at == to.at &&
         piece->to.length == to.length && !core.api->unpack(&arrival.frame, &arrival.piece, &core);
}

// Passes bytes to a fresh core as a frame that arrived on a link of its own. Returns true if the packager produces no
// piece for them, as for anything that is not a frame, they produce no event, and the core sends nothing.
static bool dropped(portal_bytes bytes) {
  memset(&core, 0, sizeof core);
  core.api = &api;
  portal_expose(&core, "sensor", "a sensor", PORTAL_NO_ACTIONS, NULL);
  sent = 0;
  int events = 0;
  portal_arrival arrival = portal_arrive(1, 0, bytes.at, bytes.length), head = arrival;
  bool piece = core.api->unpack(&head.frame, &head.piece, &core);
  for (portal_event event; portal_next(&core, &arrival, &event);) events++;
  portal_flush(&core);
  return !piece && !events && !sent;
}

// ── the file ─────────────────────────────────────────────────────────────────

static int nibble(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// Runs one line of the file: `size` bytes at `text`, which is line number `number`.
static void take(const char *text, size_t size, size_t number) {
  if (!size || text[0] == '#') return;
  size_t kind = 0, hex, end;
  while (kind < size && text[kind] != ' ') kind++;
  for (hex = end = kind + 1; end < size && text[end] != ' ';) end++;
  bool valid = kind == 5 && !memcmp(text, "valid", 5), other = kind == 5 && !memcmp(text, "other", 5), drop = kind == 4 && !memcmp(text, "drop", 4);
  bool formed = (valid || other || drop) && end > hex && (end - hex) % 2 == 0 && end + 1 < size;
  size_t length = formed ? (end - hex) / 2 : 0;
  uint8_t *bytes = malloc(3 * length + 1); // the bytes, then room to write them back and for an entry
  for (size_t i = 0; formed && bytes && i < length; i++) {
    int high = nibble(text[hex + 2 * i]), low = nibble(text[hex + 2 * i + 1]);
    formed = high >= 0 && low >= 0;
    bytes[i] = (uint8_t)(formed ? high << 4 | low : 0);
  }
  if (!formed || !bytes) {
    checks++, failed++;
    printf("  FAIL  line %zu is not `valid <hex> <name>`, `other <hex> <name>` or `drop <hex> <name>`, with the hex in lower case\n", number);
  } else {
    portal_bytes frame = { bytes, length };
    check(valid ? written_again(frame, bytes + length, bytes + 2 * length) : other ? of_another_version(frame) : dropped(frame),
          valid ? "valid" : other ? "other" : "drop", text + end + 1, size - end - 1);
  }
  free(bytes);
}

// Returns where the line that starts at `at` ends: at its line feed, or at the end of the text.
static size_t line_end(const char *text, size_t length, size_t at) {
  while (at < length && text[at] != '\n') at++;
  return at;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    printf("give the file of the paradigm's cases, examples.txt\n");
    return 2;
  }
  FILE *file = fopen(argv[1], "rb");
  if (!file) {
    printf("there is no file of the paradigm's cases at %s (make test takes its folder from PARADIGM)\n", argv[1]);
    return 1;
  }
  size_t length = 0, room = 4096;
  char *text = malloc(room);
  for (size_t got; text && (got = fread(text + length, 1, room - length, file)) > 0;) {
    length += got;
    char *more = length < room ? text : realloc(text, room *= 2);
    if (!more) free(text);
    text = more;
  }
  fclose(file);
  if (!text) return 3;
  size_t at, end = 0, number = 0;
  for (at = 0; at < length; at = end + 1) { // the format, checked before any test case runs
    end = line_end(text, length, at), number++;
    bool cr = memchr(text + at, '\r', end - at) != NULL;
    if (!cr && end - at <= 8191) continue;
    if (cr) printf("line %zu of %s holds a carriage return: a line ends with a line feed alone\n", number, argv[1]);
    else printf("line %zu of %s is longer than 8,191 bytes\n", number, argv[1]);
    free(text);
    return 1;
  }
  char version[24]; // the line that states the version of the frames that the core uses
  snprintf(version, sizeof version, "frames %d", PORTALS_FRAMES);
  for (at = 0, number = 0; at < length; at = end + 1) { // the first line that is neither a comment nor empty
    end = line_end(text, length, at), number++;
    if (end > at && text[at] != '#') break;
  }
  size_t size = at < length ? end - at : 0;
  if (size != strlen(version) || memcmp(text + at, version, size)) {
    if (size > 7 && !memcmp(text + at, "frames ", 7))
      printf("the file holds the frames of version %.*s, and the core speaks version %d: %s\n", (int)(size - 7), text + at + 7,
             PORTALS_FRAMES, argv[1]);
    else
      printf("the file holds no version of the frames, and the core speaks version %d: the first line of %s that is not "
             "a comment is to be `%s`\n", PORTALS_FRAMES, argv[1], version);
    free(text);
    return 1;
  }
  for (at = end + 1; at < length; at = end + 1) { // the test cases
    end = line_end(text, length, at), number++;
    take(text + at, end - at, number);
  }
  free(text);
  if (!checks) printf("there is no case in %s\n", argv[1]);
  printf("---\n%s, %d checks\n", failed || !checks ? "FAIL" : "PASS", checks);
  return failed || !checks ? 1 : 0;
}
