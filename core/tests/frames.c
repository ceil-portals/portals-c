// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests when the core sends a frame, and which entries the frame carries. A host and a visitor, each with one connection,
// call each other through two lists of frames, one for each direction. The test decides how long a frame is in transit,
// whether it is lost or replaced by the next one, and when a side replies to a call.
//
// A frame is written here as its sync and the indexes of its entries: "100: 2 3" has sync 100 and carries the entries 2 and
// 3. Once a visitor has entered, its entries are numbered from 2, and the host's from 101. "-" means that a flush sends no
// frame.
//
// Part 1 tests single frames, and part 2 thousands of calls. Only the tests that name portal_tick call it: everything else
// must work without a frame being resent.
#include "portals.h"
#include <stdio.h>

static int checks, failed;
static void check(const char *name, bool ok) {
  checks++;
  failed += !ok;
  printf("  %s  %s\n", ok ? "ok  " : "FAIL", name);
}

// ── two sides, and the frames between them ───────────────────────────────────

enum { WIRE = 256, OWED = 1024, NEVER = -1 };

typedef struct {
  uint32_t at; // the step in which it arrives
  size_t length;
  uint8_t bytes[PORTAL_FRAME_SIZE];
} frame;

typedef struct side side;
struct side {
  portals_core core; // first: a pointer to the core is a pointer to its side
  side *other;
  uint32_t connection;

  // Its ether.
  bool closed;                // its medium accepts no frame, so the ether drops it
  bool only_responds;         // its ether states that it can send only in the response to a frame
  bool loses;                 // the next frame is lost in transit
  bool replaces;              // one frame at a time is in transit, and one waits: the next frame replaces the one that waits
  frame wire[WIRE];           // the frames in transit to the other side
  size_t sent, taken;         // how many were sent, and how many of them the other side has read
  frame next;                 // the frame that waits
  bool waits;
  size_t replaced;            // the frames that were replaced
  frame last;                 // the latest one that was passed to `etherSend`
  size_t tries;               // the calls of `etherSend`

  // Its application.
  int late;                   // it replies to a call this many steps after it got it, or NEVER
  struct {
    portal_ref ref;
    uint32_t at;
  } owed[OWED];               // the calls that it has not replied to
  size_t owed_from, owed_to;
  unsigned made, refused;     // the calls that it made, and those for which portal_call returned 0
  unsigned got, replies;      // the calls and the replies that arrived
  bool again;                 // it makes its next call while it handles a reply
};

static side host, visitor;
static uint32_t now, latency; // the step, and how many of them a frame is in transit

static void transmit(uint32_t link, const uint8_t *bytes, size_t length, portals_core *core) {
  side *from = (side *)core;
  (void)link;
  from->tries++;
  from->last.at = now + latency, from->last.length = length;
  memcpy(from->last.bytes, bytes, length);
  bool dropped = from->closed || from->loses;
  from->loses = false;
  if (dropped) return;
  if (!from->replaces || from->sent == from->taken) {
    from->wire[from->sent++ % WIRE] = from->last;
    return;
  }
  from->replaced += from->waits;
  from->next = from->last, from->waits = true;
}

static uint32_t ninety_nine(void) { return 99; } // so the host counts from 100

static const portal_api api = { .etherSend = transmit, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                .allow = portal_anyone, .random = ninety_nine, PORTAL_CBOR, PORTAL_OPERATIONS };

static portal_connection *held(side *s) { return &getFromState(&s->core, connections)[0]; }

// Makes a call. Returns its index, or 0 if it was refused.
static const char *method = "ask";
static uint32_t call(side *s) {
  uint32_t index = portal_call(&s->core, s->connection, method, PORTAL_NONE);
  if (index) s->made++;
  else s->refused++;
  return index;
}

// Replies to the calls whose time has come, oldest first, for as long as the queue accepts replies.
static void settle(side *s) {
  while (s->owed_from != s->owed_to && s->late != NEVER && s->owed[s->owed_from % OWED].at <= now &&
         portal_reply(&s->core, &s->owed[s->owed_from % OWED].ref, PORTAL_NONE))
    s->owed_from++;
}

static void handle(side *s, const portal_event *event) {
  if (event->type == PORTAL_OPEN) s->connection = event->ref.connection;
  if (event->type == PORTAL_CALL) {
    s->got++;
    s->owed[s->owed_to % OWED].ref = event->ref;
    s->owed[s->owed_to++ % OWED].at = now + (uint32_t)s->late;
    settle(s);
  }
  if (event->type == PORTAL_REPLY) {
    s->replies++;
    if (s->again) call(s);
  }
}

static void passes(side *to, const uint8_t *bytes, size_t length) {
  portal_arrival arrival = portal_arrive(1, 0, bytes, length);
  arrival.piece.only_responds = to->only_responds;
  for (portal_event event; portal_next(&to->core, &arrival, &event);) handle(to, &event);
}

// Passes the oldest frame in transit to a side to its core, if it has arrived. Returns false if none has.
static bool reads(side *to) {
  side *from = to->other;
  const frame *oldest = &from->wire[from->taken % WIRE];
  if (from->taken == from->sent || oldest->at > now) return false;
  from->taken++;
  passes(to, oldest->bytes, oldest->length);
  if (from->waits && from->sent == from->taken) {
    from->next.at = now + latency, from->waits = false;
    from->wire[from->sent++ % WIRE] = from->next;
  }
  return true;
}

// Returns whether nothing is in transit from a side, and no entry of it waits to be acknowledged.
static bool settled(side *s) { return s->sent == s->taken && !s->waits && !getFromState(held(s), count); }

// Returns a frame as text.
static const char *text_of(const frame *f) {
  static char text[1024];
  portal_reader r = { f->bytes, f->bytes + f->length };
  portal_piece piece = { 0 };
  portal_cbor_unpack(&r, &piece, NULL);
  int at = snprintf(text, sizeof text, piece.kind == PORTAL_PIECE_HEAD ? "%u:" : "ended", (unsigned)piece.sync);
  while (portal_cbor_unpack(&r, &piece, NULL)) at += snprintf(text + at, sizeof text - (size_t)at, " %u", (unsigned)piece.index);
  return text;
}

// Flushes a side, and returns the frame that this passed to `etherSend`, or "-".
static const char *flushed(side *s) {
  size_t tries = s->tries;
  portal_flush(&s->core);
  return s->tries == tries ? "-" : text_of(&s->last);
}

// Returns whether a flush of a side sends this frame. If not, prints what it sends.
static bool sends(side *s, const char *expected) {
  const char *text = flushed(s);
  bool right = !strcmp(text, expected);
  if (!right) printf("      (the %s sends \"%s\", and not \"%s\")\n", s == &host ? "host" : "visitor", text, expected);
  return right;
}

static const char *description; // of what the host exposes, or NULL

// Starts both sides again. The visitor has entered, and nothing waits to be acknowledged.
static void start(void) {
  memset(&host, 0, sizeof host), memset(&visitor, 0, sizeof visitor);
  host.core.api = visitor.core.api = &api;
  host.other = &visitor, visitor.other = &host;
  now = 1, latency = 0;
  portal_expose(&host.core, "sensor", description, PORTAL_NO_ACTIONS, NULL);
  visitor.connection = portal_open(&visitor.core, "sensor", 1);
  for (int i = 0; i < 2; i++) portal_flush(&visitor.core), reads(&host), portal_flush(&host.core), reads(&visitor);
  portal_flush(&visitor.core), reads(&host);
}

// ── a frame built by the test ──────────────────────────────────────────────────

// Passes a frame to a side, with this sync and one entry, or with none if the entry has no kind.
static void arrives(side *to, uint32_t sync, portal_piece entry) {
  const portal_connection *c = held(to);
  portal_bytes id = { (const uint8_t *)getFromState(c, id), getFromState(c, id_length) }, name = getFromState(c, name);
  uint8_t room[32], bytes[PORTAL_FRAME_SIZE];
  portal_writer one = PORTAL_WRITER(room), w = PORTAL_WRITER(bytes);
  portal_piece head = { .kind = PORTAL_PIECE_HEAD, .from = to == &host ? id : name, .to = to == &host ? name : id, .sync = sync,
                        .count = entry.kind != 0 };
  portal_cbor_pack(&w, &head, NULL);
  if (entry.kind) {
    portal_cbor_pack(&one, &entry, NULL);
    portal_piece packed = { .kind = PORTAL_PIECE_PACKED, .body = portal_written(&one) };
    portal_cbor_pack(&w, &packed, NULL);
  }
  passes(to, bytes, w.length);
}

static const portal_piece no_entry = { 0 };
static portal_piece a_call(uint32_t index) { return (portal_piece){ .kind = PORTAL_PIECE_CALL, .index = index, .name = portal_bytes_of("ask") }; }
static portal_piece a_reply(uint32_t index, uint32_t to) { return (portal_piece){ .kind = PORTAL_PIECE_REPLY, .index = index, .reply = to }; }

// ── 1. single frames ─────────────────────────────────────────────────────────

// For each kind of frame that can arrive, the frame that a side sends then. In each case, the side makes `asks` calls
// first. The frame that arrives acknowledges `confirms` of the calls, or has sync 0 if that is -1, for a host. It carries no
// entry, a duplicate, a new entry that needs no reply, or a call, which gets a reply immediately if the side accepts it.
static void responses(void) {
  static const struct {
    side *of;
    bool only_responds;
    int asks, confirms;
    const char *sends[4], *name;
  } cases[] = {
    { &host, false, 0, 0, { "-", "2:", "3:", "3: 101" }, "a host with nothing waiting responds to entries, new or not, and to nothing else" },
    { &host, false, 2, 0, { "-", "-", "3: 101 102", "-" }, "a host with two calls waiting responds only if it accepts an entry, and then resends both" },
    { &host, false, 2, 1, { "-", "-", "3: 102", "-" }, "a host whose first call is acknowledged responds only if it accepts an entry" },
    { &host, false, 2, 2, { "-", "2:", "3:", "3: 103" }, "a host whose calls are all acknowledged responds to entries, and to nothing else" },
    { &host, false, 0, -1, { "2:", "2:", "2:", "2:" }, "a host with nothing waiting responds to sync 0" },
    { &host, false, 2, -1, { "2: 101 102", "2: 101 102", "2: 101 102", "2: 101 102" }, "a host with two calls waiting responds to sync 0 with both" },
    { &visitor, false, 0, 0, { "-", "101:", "102:", "102: 3" }, "a visitor with nothing waiting responds to entries, new or not, and to nothing else" },
    { &visitor, false, 2, 0, { "-", "-", "102: 3 4", "102: 3 4 5" }, "a visitor with two calls waiting responds only if it accepts an entry, and then resends both" },
    { &visitor, false, 2, 1, { "-", "-", "102: 4", "102: 4 5" }, "a visitor whose first call is acknowledged responds only if it accepts an entry" },
    { &visitor, false, 2, 2, { "-", "101:", "102:", "102: 5" }, "a visitor whose calls are all acknowledged responds to entries, and to nothing else" },
    { &host, true, 2, 0, { "2: 101 102", "2: 101 102", "3: 101 102", "2: 101 102" }, "a host that can only respond, with two calls waiting, responds to any frame with them" },
    { &host, true, 2, 1, { "2: 102", "2: 102", "3: 102", "2: 102" }, "a host that can only respond, whose first call is acknowledged, responds to any frame with the other" },
    { &host, true, 2, 2, { "-", "2:", "3:", "3: 103" }, "a host that can only respond, whose calls are all acknowledged, responds to entries, and to nothing else" },
  };
  for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
    side *s = cases[i].of;
    bool right = true;
    for (int kind = 0; kind < 4; kind++) {
      start();
      // First, the side accepts an entry of the other side, of which a duplicate can arrive then.
      uint32_t mine = s == &host ? 100 : 2, theirs = s == &host ? 2 : 101;
      if (s == &host) arrives(s, 100, a_reply(2, 50));
      else call(s), portal_flush(&s->core), arrives(s, 2, a_reply(101, 2));
      portal_flush(&s->core);
      for (int ask = 0; ask < cases[i].asks; ask++) call(s), portal_flush(&s->core);
      s->only_responds = cases[i].only_responds;
      arrives(s, cases[i].confirms < 0 ? 0 : mine + (uint32_t)cases[i].confirms,
              kind == 0 ? no_entry : kind == 1 ? a_reply(theirs, 50) : kind == 2 ? a_reply(theirs + 1, 50) : a_call(theirs + 1));
      right = sends(s, cases[i].sends[kind]) && right;
    }
    check(cases[i].name, right);
  }
}

static void single_frames(void) {
  static const char *const sides[] = { "host", "visitor" };
  char name[200];

  start();
  bool right = call(&visitor) && sends(&visitor, "100: 2") && call(&visitor) && sends(&visitor, "100: 2 3") && sends(&visitor, "-");
  arrives(&visitor, 2, no_entry);
  right = right && sends(&visitor, "-") && call(&visitor) && sends(&visitor, "100: 3 4");
  check("every frame carries every entry that is not acknowledged, and a frame that only acknowledges gets none in return", right);

  // While a visitor enters, each of its frames is the one with `@enter`. The host that gets it twice responds twice.
  start();
  memset(&visitor.core, 0, sizeof visitor.core);
  visitor.core.api = &api;
  visitor.connection = portal_open(&visitor.core, "sensor", 1);
  right = sends(&visitor, "0: 1") && call(&visitor) && sends(&visitor, "0: 1") && sends(&visitor, "-");
  arrives(&visitor, 1, a_reply(100, 1));
  check("while a visitor enters, each frame carries `@enter` and nothing else, and the calls follow once it has entered",
        right && sends(&visitor, "100: 2"));

  // The ether drops a frame, and the core does not know. The medium accepts frames again, but nothing makes a frame due.
  for (int which = 0; which < 2; which++) {
    side *s = which ? &visitor : &host;
    uint32_t other = which ? 1 : 100, theirs = which ? 101 : 2;
    start();
    s->closed = true;
    right = call(s) && sends(s, which ? "100: 2" : "1: 101");
    s->closed = false;
    right = right && sends(s, "-");
    arrives(s, other, no_entry);
    right = right && sends(s, "-");
    portal_tick(&s->core);
    right = right && sends(s, which ? "100: 2" : "1: 101") && sends(s, "-");
    snprintf(name, sizeof name, "a frame with a call of a %s is dropped by its ether: portal_tick resends the call", sides[which]);
    check(name, right);
    start();
    s->closed = true;
    arrives(s, other, a_reply(theirs, 50));
    right = sends(s, which ? "101:" : "2:");
    s->closed = false;
    portal_tick(&s->core);
    right = right && sends(s, "-");
    arrives(s, other, a_reply(theirs, 50));
    right = right && sends(s, which ? "101:" : "2:");
    snprintf(name, sizeof name, "a frame of a %s that only acknowledges is dropped by its ether: it is sent again when the other side resends its entry",
             sides[which]);
    check(name, right);
  }

  // Entries that do not fit in one frame, on both sides. The queue holds more calls of this method than a frame.
  method = "calibrate";
  for (int which = 0; which < 2; which++) {
    side *s = which ? &visitor : &host;
    uint32_t oldest = which ? 2 : 101, last = 0, other = which ? 1 : 100, sync = which ? 100 : 1;
    char expected[1024];
    start();
    for (uint32_t index; (index = call(s));) last = index;
    portal_flush(&s->core);
    portal_reader r = { s->last.bytes, s->last.bytes + s->last.length };
    portal_piece piece = { 0 };
    while (portal_cbor_unpack(&r, &piece, NULL)) continue;
    uint32_t fits = piece.index; // the last entry of the frame. The next one needs more bytes than are left
    size_t left = PORTAL_FRAME_SIZE - s->last.length, needs = getFromState(held(s), length) / getFromState(held(s), count);
    int at = snprintf(expected, sizeof expected, "%u:", (unsigned)sync);
    right = fits < last && left < needs && sends(s, "-");
    arrives(s, other, no_entry); // it acknowledges nothing
    right = right && sends(s, "-");
    arrives(s, oldest, no_entry); // the other side has accepted the first entry
    for (uint32_t index = oldest + 1; index <= fits + 1; index++)
      at += snprintf(expected + at, sizeof expected - (size_t)at, " %u", (unsigned)index);
    right = right && sends(s, expected) && sends(s, "-");
    snprintf(name, sizeof name, "a frame of a %s has as many entries as fit, and the others follow once the other side has accepted one, and not before",
             sides[which]);
    check(name, right);
  }
  method = "ask";
}

// A host whose medium lets it send only in the response to a frame of its visitor, as over HTTP. Its ether states that with
// `only_responds`, and drops every frame outside of `request`.

// The visitor's frame arrives, and the host responds with this frame, or with "-" for none, which the visitor reads.
static bool request(const frame *f, const char *response) {
  host.closed = false;
  passes(&host, f->bytes, f->length);
  bool right = sends(&host, response);
  host.closed = true;
  while (reads(&visitor)) continue;
  return right;
}

static void only_responses(void) {
  static const char *const nexts[] = { "a new call", "the last frame again, whose entries the host has accepted", "a frame with no entry" };
  char name[200];
  for (int next = 0; next < 3; next++) {
    start();
    host.closed = host.only_responds = true, host.late = NEVER;
    bool right = call(&visitor) && sends(&visitor, "100: 2") && request(&visitor.last, "2:") && sends(&visitor, "-");
    host.late = 0, settle(&host); // the reply is ready while no request is open
    size_t tries = host.tries;
    right = right && sends(&host, "2: 101") && host.tries == tries + 1 && !reads(&visitor);
    if (next == 0) call(&visitor), right = sends(&visitor, "100: 3") && right;
    if (next == 2) arrives(&visitor, 2, a_reply(100, 1)), right = sends(&visitor, "100:") && right; // a duplicate, to make the visitor send its sync
    right = request(&visitor.last, "2: 101") && right && visitor.replies == 1;
    snprintf(name, sizeof name, "a host that can only respond: a reply queued later is in the response to %s", nexts[next]);
    check(name, right);
  }
  start();
  host.closed = host.only_responds = true, host.late = NEVER;
  bool right = call(&visitor) && call(&visitor) && call(&visitor) && sends(&visitor, "100: 2 3 4") && request(&visitor.last, "4:");
  host.late = 0;
  for (int i = 0; i < 3; i++) {
    static const char *const queued[] = { "4: 101", "4: 101 102", "4: 101 102 103" };
    portal_reply(&host.core, &host.owed[host.owed_from++].ref, PORTAL_NONE);
    right = sends(&host, queued[i]) && right;
  }
  arrives(&visitor, 4, a_reply(100, 1));
  right = right && !reads(&visitor) && sends(&visitor, "100:") && request(&visitor.last, "4: 101 102 103") && visitor.replies == 3;
  check("a host that can only respond: three replies queued while no request is open are in one frame, the response to the next request", right);

  // The response with the reply is lost. The same frame arrives again, and its response is lost too. Then a frame with no
  // entry arrives.
  for (int link = 0; link < 2; link++) {
    bool responds = link == 0; // or both sides can send at any time
    const char *again = responds ? "2: 101" : "-";
    start();
    host.only_responds = responds, host.loses = true;
    right = call(&visitor) && sends(&visitor, "100: 2") && request(&visitor.last, "2: 101") && !visitor.replies;
    frame asked = visitor.last;
    host.loses = responds;
    right = request(&asked, again) && right && !visitor.replies;
    arrives(&host, 100, no_entry);
    host.closed = false;
    right = sends(&host, again) && right && reads(&visitor) == responds && visitor.replies == responds;
    check(responds ? "a host that can only respond: the response with a reply is lost, and the same frame again and a frame with no entry each get it, "
                     "without portal_tick"
                   : "over a link on which both sides can send at any time, the same two frames get no frame in return", right);
  }
}

static void declined_and_lost(void) {
  // Rule 8: two calls that cross. The host does not accept the visitor's call while its own is not acknowledged.
  start();
  bool right = call(&visitor) && call(&host) && sends(&visitor, "100: 2") && sends(&host, "1: 101");
  right = reads(&host) && right && !host.got && sends(&host, "-");
  right = reads(&visitor) && right && visitor.got == 1 && sends(&visitor, "101: 2 3"); // the call again, and the reply to the host's
  right = reads(&host) && right && host.got == 1 && host.replies == 1 && sends(&host, "3: 102");
  right = reads(&visitor) && right && visitor.replies == 1;
  check("a call that the host does not accept, because its own call is not acknowledged, is in the visitor's next frame after the host's",
        right);

  // Rule 8: calls that the core replies to itself, more than its queue has room for replies.
  static char text[PORTAL_FRAME_SIZE - 75]; // with this description, a frame has room for one reply
  memset(text, 'd', sizeof text - 1);
  description = text;
  start();
  description = NULL;
  unsigned asked = 0;
  while (asked < 12 && portal_call(&visitor.core, visitor.connection, "@describe", PORTAL_NONE)) asked++;
  portal_flush(&visitor.core), reads(&host);
  uint32_t accepted = getFromState(held(&host), sync);
  right = accepted >= 2 && accepted < 1 + asked;
  portal_flush(&host.core), reads(&visitor);
  portal_flush(&visitor.core);
  portal_reader r = { visitor.last.bytes, visitor.last.bytes + visitor.last.length };
  portal_piece piece = { 0 };
  portal_cbor_unpack(&r, &piece, NULL), portal_cbor_unpack(&r, &piece, NULL);
  right = right && piece.index == accepted + 1; // the first call that was not accepted
  for (int i = 0; i < 1000 && (reads(&host) || reads(&visitor)); i++) portal_flush(&host.core), portal_flush(&visitor.core);
  check("calls that the host does not accept, because its queue has no room for the replies, are in the visitor's next frame after the host's",
        right && visitor.replies == asked);

  // A lost frame. Without portal_tick, the next frame of its side carries its entries too.
  start();
  visitor.loses = true;
  right = call(&visitor) && sends(&visitor, "100: 2") && !reads(&host) && sends(&visitor, "-");
  portal_tick(&visitor.core);
  right = right && sends(&visitor, "100: 2") && reads(&host) && host.got == 1;
  check("a frame with a call is lost: portal_tick resends it", right);
  start();
  host.loses = true;
  right = call(&visitor) && sends(&visitor, "100: 2") && reads(&host) && sends(&host, "2: 101") && !reads(&visitor);
  portal_tick(&host.core);
  right = right && sends(&host, "2: 101") && reads(&visitor) && visitor.replies == 1;
  check("a frame with a reply is lost: portal_tick resends it", right);
  start();
  visitor.loses = true;
  right = call(&visitor) && sends(&visitor, "100: 2") && !reads(&host) && call(&visitor) && sends(&visitor, "100: 2 3") && reads(&host) &&
          host.got == 1 && sends(&host, "2: 101") && reads(&visitor) && visitor.replies == 1;
  check("a frame with a call is lost: without portal_tick, the visitor's frame with the next call carries it too", right);
  start();
  visitor.late = NEVER;
  right = call(&host) && sends(&host, "1: 101") && reads(&visitor) && sends(&visitor, "101:") && reads(&host);
  host.loses = true;
  right = right && call(&visitor) && sends(&visitor, "101: 2") && reads(&host) && sends(&host, "2: 102") && !reads(&visitor);
  visitor.late = 0, settle(&visitor); // the reply to the host's call
  right = right && sends(&visitor, "101: 2 3") && reads(&host) && sends(&host, "3: 102") && reads(&visitor) && visitor.replies == 1;
  check("a frame with a reply is lost: without portal_tick, the host's next frame, which acknowledges an entry, carries it too", right);
}

// ── 2. many calls ────────────────────────────────────────────────────────────

// How calls are made. A side's application runs one loop. With `single`, each iteration reads at most one frame, and calls
// before its flush. Otherwise it reads every frame that has arrived, and flushes after each frame and after each call.
typedef struct {
  const char *name;
  side *by;       // the side that calls, or NULL for both
  int callers;    // the callers of each side, each with one call at a time, or 0 for a call every `every` steps
  bool per_run;   // a caller makes its next call while the reply is handled, before the flush, and otherwise after it
  bool single;
  uint32_t every, latency;
  int late;       // the steps until a call gets its reply, or NEVER
  bool full;      // more calls are made than the other side can accept, so the queue fills up, and calls are refused
} load;

// The link of a load: `plain` carries every frame. `replacing` has one frame at a time in transit in each direction, and the
// next frame replaces one that waits. Over `responding`, the host can only respond.
typedef enum { PLAIN, REPLACING, RESPONDING } link_kind;

// What came of a load: whether every call arrived once and got its reply, and then nothing was left to send; how many
// calls were refused; if it ended, the frames for its first and its last tenth; and the most frames in transit.
typedef struct {
  bool ended;
  unsigned refused;
  size_t first, last, most;
} result;

static bool calls_in(const load *l, const side *s) { return !l->by || l->by == s; }

static void iterate(const load *l, side *s, bool calling) {
  bool timed = calling && !l->callers && calls_in(l, s) && now % l->every == 0, read;
  if (timed && !l->single) call(s), portal_flush(&s->core);
  do {
    unsigned replies = s->replies;
    read = reads(s);
    s->closed = s->only_responds && !read; // a request is open until the flush
    if (timed && l->single) call(s);
    settle(s);
    portal_flush(&s->core);
    if (calling && l->callers && !l->per_run)
      for (; replies < s->replies; replies++) call(s), portal_flush(&s->core);
  } while (read && !l->single);
}

static result run(const load *l, unsigned calls, link_kind link) {
  // The calls before the first tenth. By then, replies arrive too, a queue that fills up is full, and an index needs three
  // bytes, as many as at the end.
  unsigned warm = 600 + (l->late > 0 ? 2 * (unsigned)l->late / l->every : 0);
  result r = { false, 0, 0, 0, 0 };
  size_t tenths[11] = { 0 };
  start();
  latency = l->latency;
  host.late = visitor.late = l->late;
  host.replaces = visitor.replaces = link == REPLACING, host.only_responds = link == RESPONDING;
  side *sides[] = { &visitor, &host };
  for (int i = 0; i < 2; i++)
    for (int c = 0; calls_in(l, sides[i]) && c < l->callers; c++) sides[i]->again = l->per_run, call(sides[i]), portal_flush(&sides[i]->core);
  size_t steps = 0, limit = (size_t)(calls + warm) * (3 * l->latency + l->every + 10) + 4000;
  bool calling = true, quiet = false;
  for (; steps < limit && !quiet; steps++, now++) {
    size_t frames = host.sent + visitor.sent, made = host.made + visitor.made, flying = frames - host.taken - visitor.taken;
    if (made < warm) tenths[0] = frames;
    else if (made < warm + calls) tenths[(made - warm) / (calls / 10) + 1] = frames;
    if (calling && made >= warm + calls) calling = host.again = visitor.again = false, r.refused = host.refused + visitor.refused;
    if (flying > r.most) r.most = flying;
    if (flying > WIRE - 32) break; // frames accumulate
    for (int i = 0; i < 2; i++) iterate(l, sides[i], calling);
    quiet = !calling && settled(&host) && settled(&visitor);
  }
  if (quiet) r.first = tenths[1] - tenths[0], r.last = tenths[10] - tenths[9];
  r.ended = quiet && host.got == visitor.made && visitor.got == host.made &&
            (l->late == NEVER || (host.replies == host.made && visitor.replies == visitor.made));
  return r;
}

// Returns whether the last tenth of the calls needed as many frames as the first, or at most 1 in 20 more, because an
// exchange of several calls can continue over the end of a tenth.
static bool steady(result r) { return r.first && r.last <= r.first + r.first / 20; }

static void many_calls(void) {
  enum { FITS = (PORTAL_FRAME_SIZE - 28) / 9, FAR = (FITS + 1) / 2 }; // FITS: the calls in one frame. 2 * FAR + 1 calls wait
  static const load loads[] = {
    { "an awaited loop of the visitor, with a frame after each event", &visitor, 1, false, true, 1, 0, 0, false },
    { "an awaited loop of the visitor, with one frame per run", &visitor, 1, true, true, 1, 0, 0, false },
    { "2 callers of the visitor, with a frame after each event", &visitor, 2, false, true, 1, 0, 0, false },
    { "4 callers of the visitor, with one frame per run", &visitor, 4, true, true, 1, 0, 0, false },
    { "8 callers of the visitor, with a frame after each event", &visitor, 8, false, true, 1, 0, 0, false },
    { "8 callers of the visitor, with one frame per run", &visitor, 8, true, true, 1, 0, 0, false },
    { "8 callers of the host, with a frame after each event", &host, 8, false, true, 1, 0, 0, false },
    { "4 callers on each side, with a frame after each event", NULL, 4, false, true, 1, 0, 0, false },
    { "4 callers on each side, with one frame per run, 5 steps each way", NULL, 4, true, true, 1, 5, 0, false },
    { "a call of the host every step, 3 steps each way, with an immediate reply", &host, 0, false, false, 1, 3, 0, false },
    { "a call of the host every step, 3 steps each way, with a reply 20 steps later", &host, 0, false, false, 1, 3, 20, false },
    { "a call of the host every step, 3 steps each way, with a reply 700 steps later", &host, 0, false, false, 1, 3, 700, false },
    { "a call of the host every step, 3 steps each way, with no reply", &host, 0, false, false, 1, 3, NEVER, false },
    { "a call of the visitor every step, 3 steps each way, with no reply", &visitor, 0, false, false, 1, 3, NEVER, false },
    { "a call of the visitor every 21 steps, 10 steps each way, one flush in each step", &visitor, 0, false, true, 21, 10, 0, false },
    // From here on, the other side accepts fewer calls than are made: a host accepts one in each round trip while it replies,
    // and a visitor as many as fit in a frame.
    { "a call of the visitor every step, 3 steps each way, one flush in each step", &visitor, 0, false, true, 1, 3, 0, true },
    { "a call of the visitor every step, 100 steps each way, one flush in each step", &visitor, 0, false, true, 1, 100, 0, true },
    { "a call of the visitor every step, 3 steps each way", &visitor, 0, false, false, 1, 3, 0, true },
    { "a call of the visitor every step, 20 steps each way", &visitor, 0, false, false, 1, 20, 0, true },
    { "a call of the visitor every 15 steps, 10 steps each way", &visitor, 0, false, false, 15, 10, 0, true },
    { "a call of the host every step, so far away that not all calls that wait fit in a frame, with an immediate reply", &host, 0, false, false, 1,
      FAR, 0, true },
    { "a call of the host every step, so far away that not all calls that wait fit in a frame, with no reply", &host, 0, false, false, 1, FAR,
      NEVER, true },
    { "a call of the host every step, 100 steps each way, with no reply", &host, 0, false, false, 1, 100, NEVER, true },
  };
  char name[320];
  for (int link = PLAIN; link <= RESPONDING; link++)
    for (size_t i = 0; i < sizeof loads / sizeof *loads; i++) {
      static const char *const links[] = { "", "each frame that waits is replaced by the next one: ", "the host can only respond: " };
      const load *l = &loads[i];
      if (link == RESPONDING && (l->by != &visitor || !l->callers)) continue; // the visitor sends the next request once it has the reply
      unsigned calls = l->latency > 20 && l->late != NEVER ? 300 : 3000; // one call for each round trip needs many steps
      // For each call, one frame carries it, and one has its reply. Without one frame per run, a third one acknowledges the
      // reply. There is a fourth one if the call did not fit in the first, or if a host that can only respond has other
      // replies to send in the response to the third.
      size_t enough = (l->per_run ? 2 : l->full || link == RESPONDING ? 4 : 3) * calls / 10;
      result r = run(l, calls, (link_kind)link);
      size_t replaced = host.replaced + visitor.replaced;
      int at = snprintf(name, sizeof name, "%s%s: %u calls need %zu frames in the first tenth and %zu in the last, at most %zu in transit", links[link],
                        l->name, calls, r.first, r.last, r.most);
      if (link == REPLACING) snprintf(name + at, sizeof name - (size_t)at, ", %zu replaced", replaced);
      else if (l->full) snprintf(name + at, sizeof name - (size_t)at, ", %u refused", r.refused);
      check(name, r.ended && steady(r) && r.last <= enough + enough / 20 && (link == REPLACING || l->full || !r.refused) &&
                    (link != RESPONDING || host.sent <= visitor.sent));
    }
}

// Runs at random: each side calls, reads what has arrived, replies immediately or later and flushes, or does not. Then no call
// is made any more, and everything must end without portal_tick. The generator has a fixed seed.
static uint32_t random32(void) {
  static uint32_t state = 2463534242u;
  state ^= state << 13, state ^= state >> 17, state ^= state << 5;
  return state;
}

static void random_runs(void) {
  enum { RUNS = 400, STEPS = 300 };
  side *const sides[] = { &visitor, &host };
  unsigned left = 0, calls = 0;
  size_t replaced = 0;
  for (int run = 0; run < RUNS; run++) {
    uint32_t mix = random32();
    bool quiet = false;
    start();
    latency = mix % 8;
    host.replaces = visitor.replaces = mix & 8;
    for (int step = 0; step < 100 * STEPS && !quiet; step++, now++) {
      quiet = step > STEPS;
      for (int i = 0; i < 2; i++) {
        side *s = sides[i];
        uint32_t dice = step < STEPS ? random32() : 0;
        if (s->sent - s->taken > WIRE - 2) break; // frames accumulate
        if (step < STEPS && dice % 8 < (mix >> (8 + 4 * i)) % 6) call(s);
        s->late = (int)(dice >> 8 & (mix >> 16 & 15));
        if (!(dice >> 12 & 3)) reads(s);
        settle(s);
        if (!(dice >> 14 & 1)) portal_flush(&s->core);
        quiet = quiet && settled(s) && s->owed_from == s->owed_to;
      }
    }
    left += !quiet || host.got != visitor.made || visitor.got != host.made || host.replies != host.made || visitor.replies != visitor.made;
    calls += host.made + visitor.made, replaced += host.replaced + visitor.replaced;
  }
  char name[200];
  snprintf(name, sizeof name, "%d runs at random with %u calls and %zu replaced frames: each run ends without portal_tick, with one reply for each call",
           RUNS, calls, replaced);
  check(name, !left && replaced);
  if (left) printf("      (%u of the runs did not)\n", left);
}

int main(void) {
  printf("limits: queue %d, frame %d\n", PORTAL_QUEUE_SIZE, PORTAL_FRAME_SIZE);
  printf("1. single frames\n");
  responses();
  single_frames();
  only_responses();
  declined_and_lost();
  printf("2. many calls\n");
  many_calls();
  random_runs();
  printf("---\n%s, %d checks\n", failed ? "FAIL" : "PASS", checks);
  return failed ? 1 : 0;
}
