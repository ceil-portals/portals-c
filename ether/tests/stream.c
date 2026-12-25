// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the stream ether of ether-stream.h: a host and a visitor, each a core over a stream ether, connected by
// a pipe in memory whose bytes the test can hold back, release a byte at a time, add to, and close. Each side
// runs the loop of ether.h, ether_step, and where a test counts polls, the test polls one side itself. The clock is
// this program's own. Each test prints one line. It exits with 1 if any test fails.
#include "ether-stream.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static int checks, failed;

static bool check(bool ok, const char *format, ...) {
  va_list args;
  va_start(args, format);
  printf("  %s  ", ok ? "ok  " : "FAIL");
  vprintf(format, args);
  printf("\n");
  va_end(args);
  checks++;
  failed += !ok;
  return ok;
}

// ── the pipe in memory ───────────────────────────────────────────────────────

// One end of the pipe: the bytes that arrived at it and have not been read yet, and the calls its stream ether made.
typedef struct end end;
struct end {
  end *other;             // where the bytes it puts arrive
  uint8_t bytes[1 << 17]; // what arrived, oldest first
  size_t count;
  bool closing;           // once what arrived is read, `get` reports that the stream closed, once
  unsigned gets, puts;    // the calls to get and to put
  unsigned waited;        // the calls to get that found nothing while allowed to wait: each would wait its full timeout
};

static end host_end, visitor_end;
// The clock, in milliseconds. It moves on only in a `get`, while no byte is on its way to either end.
static uint32_t now;

static void give(end *to, const uint8_t *bytes, size_t length) {
  if (length > sizeof to->bytes - to->count) exit(3); // the test's pipe is too small
  memcpy(to->bytes + to->count, bytes, length);
  to->count += length;
}

// Takes out what is waiting at an end, to be put back a part at a time.
static size_t take_out(end *from, uint8_t *into) {
  size_t length = from->count;
  memcpy(into, from->bytes, length);
  from->count = 0;
  return length;
}

static int get(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms) {
  end *here = stream->context;
  size_t length = size < here->count ? size : here->count;
  here->gets++;
  if (!length && here->closing) {
    here->closing = false;
    return -1;
  }
  here->waited += !length && wait_ms > 0;
  if (!length && !here->other->count) now += (uint32_t)wait_ms;
  memcpy(into, here->bytes, length);
  memmove(here->bytes, here->bytes + length, here->count -= length);
  return (int)length;
}

static void put(ether_stream *stream, const uint8_t *bytes, size_t length) {
  end *here = stream->context;
  here->puts++;
  give(here->other, bytes, length);
}

// ── the cores ────────────────────────────────────────────────────────────────

static portals_core host, visitor;

// What each side's handle callback received, and what reached its core: the core's context.
typedef struct {
  unsigned reached;        // the frames passed to the core
  uint32_t who;            // the sender of the latest call into what this side exposes
  unsigned opens, closes;
  portal_code closed_with; // the latest close: its code and message
  char closed_saying[48];
  uint32_t asked;          // the call this side is waiting for, and its reply
  unsigned replies;
  portal_code code;
  size_t length;
  uint8_t answer[PORTAL_FRAME_SIZE];
} told;
static told host_told, visitor_told;

// The packager is first called with a piece that has nothing read yet, once for each frame passed to the core.
static bool unpack(portal_reader *from, portal_piece *piece, portals_core *core) {
  told *t = getFromState(core, context);
  t->reached += !piece->kind;
  return portal_cbor_unpack(from, piece, core);
}

static bool allow(const portal_event *call, portals_core *core) {
  told *t = getFromState(core, context);
  t->who = call->who;
  return true;
}

static uint32_t random32(void) { // good enough for a test, not for a device
  static uint32_t seed = 2463534242u;
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed;
}

static const portal_api api = { ETHER_MEMBERS, .allow = allow, .random = random32, .unpack = unpack, .pack = portal_cbor_pack, PORTAL_OPERATIONS };

// The lamp's one action: it returns its payload.
static portal_code echo(const portal_event *call, portal_writer *answer, const void *context) {
  (void)context;
  portal_write_packed(answer, call->body);
  return PORTAL_OK;
}
static const portal_action lamp_actions[] = { { "echo", echo } };

static void handle(const portal_event *event, portals_core *core) {
  told *t = getFromState(core, context);
  if (event->type == PORTAL_OPEN) t->opens++;
  if (event->type == PORTAL_CLOSE) {
    t->closes++;
    t->closed_with = event->code;
    snprintf(t->closed_saying, sizeof t->closed_saying, "%.*s", (int)event->body.length, event->body.at ? (const char *)event->body.at : "");
  }
  if (event->type == PORTAL_REPLY && event->ref.index == t->asked) {
    t->replies++;
    t->code = event->code;
    t->length = event->body.length;
    if (t->length) memcpy(t->answer, event->body.at, t->length);
  }
}

static ether_stream host_stream, visitor_stream;
static ether *host_ether, *visitor_ether;

// The visitor calls echo, and its frame is sent immediately.
static void ask(uint32_t visit, portal_bytes payload) {
  visitor_told.asked = portal_call(&visitor, visit, "echo", payload);
  visitor_told.replies = 0;
  portal_flush(&visitor);
}

static bool answered(portal_bytes body) {
  const told *t = &visitor_told;
  return t->asked && t->replies == 1 && t->code == PORTAL_OK && t->length == body.length && !memcmp(t->answer, body.at, body.length);
}

// The loop of ether.h: each step runs it once for each side.
static void steps(int count) {
  while (count-- > 0) {
    ether_step(host_ether, now, 1000);
    ether_step(visitor_ether, now, 1000);
  }
}

// One poll of the host, which passes on what arrived. Returns true if bytes arrived and `frames` frames were
// passed on.
static bool host_polls(unsigned frames) {
  unsigned reached = host_told.reached;
  return host_ether->poll(host_ether, 1000) && host_told.reached == reached + frames;
}

int main(void) {
  static const uint8_t hello[] = { 0x65, 'h', 'e', 'l', 'l', 'o' }, one[] = { 0x63, 'o', 'n', 'e' }, two[] = { 0x63, 't', 'w', 'o' },
                       empty[] = { 0, 0 };
  static uint8_t frame_of_host[256], frame_of_visitor[256], held[512], longer[2 + 300], big[0x10000];
  for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 7 + 3);
  memset(longer, 0xFF, sizeof longer);
  longer[0] = 300 >> 8, longer[1] = 300 & 0xFF;
  host_end.other = &visitor_end;
  visitor_end.other = &host_end;
  host_ether = ether_stream_init(&host_stream, get, put, frame_of_host, sizeof frame_of_host);
  visitor_ether = ether_stream_init(&visitor_stream, get, put, frame_of_visitor, sizeof frame_of_visitor);
  host_stream.context = &host_end;
  visitor_stream.context = &visitor_end;
  host_stream.who = 7; // the host's end reports its visitor's identity as 7
  setInState(&host, context, &host_told);
  setInState(&visitor, context, &visitor_told);
  bool plain = host_ether == &host_stream.base && !host_ether->listen && !host_ether->unlisten;
  if (!ether_plug(host_ether, &host, &api) || !ether_plug(visitor_ether, &visitor, &api)) return 3;
  ether_on_event(host_ether, handle);
  ether_on_event(visitor_ether, handle);

  portal_expose(&host, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
  uint32_t visit = portal_open(&visitor, "lamp", ETHER_STREAM_LINK);
  bool untouched = !host_end.gets && !host_end.puts && !visitor_end.gets && !visitor_end.puts;

  portal_flush(&visitor); // `@enter`, in one piece
  bool whole = host_end.count > 2 && host_polls(1) && !host_end.count;
  steps(4);
  bool opened = visit && host_told.opens == 1 && visitor_told.opens == 1;
  ask(visit, (portal_bytes){ hello, sizeof hello });
  size_t length = take_out(&host_end, held), at = 0;
  unsigned waits = host_end.waited;
  bool each = length > 3;
  while (each && at < length) {
    give(&host_end, held + at++, 1);
    each = host_polls(at == length);
  }
  each = each && host_end.waited == waits;
  steps(4);
  check(whole && opened && each && answered((portal_bytes){ hello, sizeof hello }),
        "a frame that arrives in one piece is taken at one poll, and one that arrives a byte at a time over %zu polls at the last, "
        "no poll waiting after its byte: the visit opens, and echo is answered",
        length);
  check(host_told.who == 7, "who the stream vouches for reaches the calls: `allow` is told %u", (unsigned)host_told.who);

  ask(visit, (portal_bytes){ one, sizeof one });
  size_t first = host_end.count;
  ask(visit, (portal_bytes){ two, sizeof two });
  size_t both = host_end.count;
  unsigned waited = host_end.waited;
  bool one_each = first > 2 && both > first && host_polls(1) && host_end.count == both - first && host_polls(1) && !host_end.count &&
                  host_end.waited == waited;
  steps(6);
  check(one_each && answered((portal_bytes){ two, sizeof two }),
        "two frames that are there at once are taken one at each poll, the second without waiting, and the calls are answered");

  give(&host_end, longer, sizeof longer);
  ask(visit, (portal_bytes){ one, sizeof one });
  bool long_over = host_polls(0) && host_polls(1);
  steps(4);
  long_over = long_over && answered((portal_bytes){ one, sizeof one });
  give(&host_end, empty, sizeof empty);
  ask(visit, (portal_bytes){ two, sizeof two });
  bool empty_over = host_polls(0) && host_polls(1);
  steps(4);
  empty_over = empty_over && answered((portal_bytes){ two, sizeof two });
  check(long_over && empty_over,
        "a frame of 300 bytes, longer than the buffer of %zu, and a frame of no bytes are each passed over at a poll, and the frame "
        "after each is taken at the next: its call is answered",
        sizeof frame_of_host);

  ask(visit, (portal_bytes){ hello, sizeof hello });
  take_out(&host_end, held);
  give(&host_end, held, 5); // its head and three of its bytes, and then the pipe closes, at both ends
  host_end.closing = visitor_end.closing = true;
  unsigned closes = host_told.closes, visitor_closes = visitor_told.closes, opens = visitor_told.opens;
  bool ended = host_ether->poll(host_ether, 1000) && !host_stream.have && host_told.closes == closes + 1 &&
               host_told.closed_with == PORTAL_GONE && !strcmp(host_told.closed_saying, "the stream closed");
  steps(1);
  ended = ended && visitor_told.closes == visitor_closes + 1 && !host_end.closing && !visitor_end.closing;
  visit = portal_open(&visitor, "lamp", ETHER_STREAM_LINK);
  portal_flush(&visitor);
  bool again = host_polls(1);
  steps(4);
  check(ended && again && visitor_told.opens == opens + 1,
        "the stream closing in the middle of a frame drops what was read and ends the link: the host hears the close of its "
        "connection, with gone and \"%s\", and the frame after it is taken whole: a new visit opens",
        host_told.closed_saying);

  unsigned puts = host_end.puts;
  host_ether->send(host_ether, ETHER_STREAM_LINK, big, 300);
  bool sent = visitor_end.count == 302 && visitor_end.bytes[0] == 0x01 && visitor_end.bytes[1] == 0x2C && !memcmp(visitor_end.bytes + 2, big, 300);
  visitor_end.count = 0;
  host_ether->send(host_ether, ETHER_STREAM_LINK, big, 0xFFFF);
  sent = sent && visitor_end.count == 0x10001 && visitor_end.bytes[0] == 0xFF && visitor_end.bytes[1] == 0xFF &&
         !memcmp(visitor_end.bytes + 2, big, 0xFFFF);
  visitor_end.count = 0;
  host_ether->send(host_ether, ETHER_STREAM_LINK, big, 0x10000);
  check(sent && host_end.puts == puts + 4 && !visitor_end.count,
        "what it sends is the length in two bytes, high byte first, and the frame: 300 bytes, and 65,535; a frame of 65,536 is not sent");

  unsigned gets = visitor_end.gets;
  puts = visitor_end.puts;
  portal_close(&visitor, visit);
  bool left = visitor_end.gets == gets && visitor_end.puts == puts + 2; // the ended frame: its length, then its bytes
  closes = host_told.closes;
  steps(2);
  gets = host_end.gets;
  puts = host_end.puts;
  portal_unexpose(&host, "lamp");
  check(plain && untouched && left && host_told.closes == closes + 1 && host_end.gets == gets && host_end.puts == puts,
        "an ether with no listen and no unlisten is plugged and used: an expose, a visit and their ends call nothing of it, but for "
        "the ended frame that leaving sends");

  unsigned reached = host_told.reached;
  visitor_closes = visitor_told.closes;
  uint32_t late = portal_open(&visitor, "lamp", ETHER_STREAM_LINK);
  steps(3);
  check(late && host_told.reached > reached && visitor_told.closes == visitor_closes + 1 && visitor_told.closed_with == PORTAL_GONE,
        "on such an ether a frame for a name that was taken back still reaches the core, which answers it with the ended frame "
        "and gone");

  if (failed) printf("%d of the %d checks of the stream ether are NOT right\n", failed, checks);
  else printf("all %d checks of the stream ether are right\n", checks);
  return failed ? 1 : 0;
}
