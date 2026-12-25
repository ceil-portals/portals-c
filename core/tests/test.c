// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The tests: nodes in one process, joined by a wire that can lose a frame. Part 1 tests one visitor
// and one exposed name. Part 2 tests more than one of everything. Part 3 tests the rules of version 1, one
// by one. Part 4 tests the limits: a full queue, a full table, truncated or damaged frames, and invalid
// ids. Part 5 is a long random run over a wire that loses, duplicates and reorders frames. Part 6 tests
// the scope: a feature that replaces a member, what the ether was asked to listen for, a table with an
// omitted member, and a table with no `allow`. Part 7 tests the actions: names exposed with actions,
// whose calls the core handles, and a host whose frames have little room for a reply. Part 8 tests how
// the application ends a call, a link that has ended, and the helpers for values.
//
// The tests act as the ether: a node's link may be shared with other ends, and then a frame reaches
// the node's core only if it is addressed to an id that the core listens for.
//
// When FRAMES_OUT names a file, every frame a core passes to `etherSend` is appended to it, as one
// line of lowercase hex. Frames written by hand are not.
#include "portals.h"
#include <stdio.h>
#include <stdlib.h>

static int checks, failed;
static void check(const char *name, bool ok) {
  checks++;
  failed += !ok;
  printf("  %s  %s\n", ok ? "ok  " : "FAIL", name);
}

// ── values ───────────────────────────────────────────────────────────────────
// The helpers here that pack a value or a frame write with `w`, a writer over a buffer of the caller's.

static portal_bytes pack_uint(portal_writer w, uint32_t number) {
  portal_write(&w, PORTAL_UINT, number);
  return portal_written(&w);
}
static portal_bytes pack_text(portal_writer w, portal_bytes text) {
  portal_write_bytes(&w, PORTAL_TEXT, text);
  return portal_written(&w);
}
static portal_bytes pack_pair(portal_writer w, const char *key, portal_bytes text, uint32_t number) { // { key: string or number }
  portal_write(&w, PORTAL_MAP, 1);
  portal_write_text(&w, key);
  if (text.at) portal_write_bytes(&w, PORTAL_TEXT, text);
  else portal_write(&w, PORTAL_UINT, number);
  return portal_written(&w);
}
static uint32_t as_uint(portal_bytes value) {
  portal_reader r = portal_reader_of(value);
  uint32_t number = portal_read(&r, PORTAL_UINT);
  return r.at ? number : UINT32_MAX;
}
static portal_bytes as_text(portal_bytes value) {
  portal_reader r = portal_reader_of(value);
  return portal_read_bytes(&r, PORTAL_TEXT);
}
static uint32_t pair_number(portal_bytes value) { // the number in { key: number }
  portal_reader r = portal_reader_of(value);
  portal_read(&r, PORTAL_MAP);
  portal_read_bytes(&r, PORTAL_TEXT);
  uint32_t number = portal_read(&r, PORTAL_UINT);
  return r.at ? number : UINT32_MAX;
}
static bool same_bytes(portal_bytes one, portal_bytes other) {
  return one.length == other.length && (!one.length || !memcmp(one.at, other.at, one.length));
}
// The reply to @describe for a name exposed with no actions, written by hand: { "id": name, "description": what, "actions": {} }.
// With no name, the reply of a visitor that provides no actions, with no "id": { "description": what, "actions": {} }.
static portal_bytes described(portal_writer w, const char *name, const char *what) {
  portal_write(&w, PORTAL_MAP, name ? 3u : 2u);
  if (name) portal_write_text(&w, "id"), portal_write_text(&w, name);
  portal_write_text(&w, "description");
  portal_write_text(&w, what);
  portal_write_text(&w, "actions");
  portal_write(&w, PORTAL_MAP, 0);
  return portal_written(&w);
}
// Fills `room` with a description that makes the reply to @describe of "wide", exposed with no actions, `size` bytes
// long: { "id": "wide", "description": "bb...b", "actions": {} } takes 30 bytes plus the description's head and bytes.
static void answering(char *room, size_t size) {
  size_t text = size - 31; // with a one-byte head, for a string shorter than 24 bytes
  if (text >= 24) text--;  // a two-byte head
  if (text >= 256) text--; // a three-byte head
  memset(room, 'b', text);
  room[text] = 0;
}

// Prints one packed item the way CBOR is usually written. Wrapped bytes are opened and shown as <...>.
static void show(portal_reader *r) {
  uint8_t type = r->at && r->at < r->end ? *r->at >> 5 : 7;
  if (type == PORTAL_UINT) {
    printf("%u", (unsigned)portal_read(r, type));
  } else if (type == PORTAL_TEXT) {
    portal_bytes text = portal_read_bytes(r, type);
    printf("\"%.*s\"", (int)text.length, text.at ? (const char *)text.at : "");
  } else if (type == PORTAL_BYTES) {
    portal_reader inner = portal_reader_of(portal_read_bytes(r, type));
    printf("<");
    while (inner.at && inner.at < inner.end) show(&inner);
    printf(">");
  } else if (type == PORTAL_LIST || type == PORTAL_MAP) {
    uint32_t items = portal_read(r, type) * (type == PORTAL_MAP ? 2 : 1);
    printf(type == PORTAL_MAP ? "{" : "[");
    for (uint32_t i = 0; i < items && r->at; i++) {
      if (i) printf(type == PORTAL_MAP && i % 2 ? ": " : ", ");
      show(r);
    }
    printf(type == PORTAL_MAP ? "}" : "]");
  } else {
    printf("?");
    r->at = r->end = NULL;
  }
}

// ── frames written by hand ───────────────────────────────────────────────────

// A connection frame: [0, from, to, sync, [entry, ...]]. Each entry is passed already packed, and wrapped here.
static size_t written(portal_writer w, portal_bytes from, portal_bytes to, uint32_t sync, uint32_t count, const portal_bytes *entries) {
  portal_write(&w, PORTAL_LIST, 5);
  portal_write(&w, PORTAL_UINT, 0);
  portal_write_bytes(&w, PORTAL_TEXT, from);
  portal_write_bytes(&w, PORTAL_TEXT, to);
  portal_write(&w, PORTAL_UINT, sync);
  portal_write(&w, PORTAL_LIST, count);
  for (uint32_t i = 0; i < count; i++) portal_write_bytes(&w, PORTAL_BYTES, entries[i]);
  return w.length;
}
// An entry that calls: [index, name].
static portal_bytes calling(portal_writer w, uint32_t index, const char *name) {
  portal_write(&w, PORTAL_LIST, 2);
  portal_write(&w, PORTAL_UINT, index);
  portal_write_text(&w, name);
  return portal_written(&w);
}
// An entry that replies: [index, reply, code, body?]. The body is a payload for code 0, and a message otherwise.
static portal_bytes replying(portal_writer w, uint32_t index, uint32_t reply, uint32_t code, portal_bytes body) {
  portal_write(&w, PORTAL_LIST, 3 + (body.at != NULL));
  portal_write(&w, PORTAL_UINT, index);
  portal_write(&w, PORTAL_UINT, reply);
  portal_write(&w, PORTAL_UINT, code);
  if (body.at) portal_write_bytes(&w, code ? PORTAL_TEXT : PORTAL_BYTES, body);
  return portal_written(&w);
}
// The ended frame: [3, from, to, code?, message?]. No code at all if `code` is UINT32_MAX.
static size_t ending(portal_writer w, portal_bytes from, portal_bytes to, uint32_t code, const char *message) {
  portal_write(&w, PORTAL_LIST, code == UINT32_MAX ? 3 : 4 + (message != NULL));
  portal_write(&w, PORTAL_UINT, 3);
  portal_write_bytes(&w, PORTAL_TEXT, from);
  portal_write_bytes(&w, PORTAL_TEXT, to);
  if (code != UINT32_MAX) portal_write(&w, PORTAL_UINT, code);
  if (code != UINT32_MAX && message) portal_write_text(&w, message);
  return w.length;
}
// A frame of another version: [which, from, to, 0, [<[1, "@enter"]>]]. After its ids, it has the items of a frame that begins
// a connection, which a core must not read.
static size_t another(portal_writer w, uint32_t which, portal_bytes from, portal_bytes to) {
  uint8_t room[16];
  portal_write(&w, PORTAL_LIST, 5);
  portal_write(&w, PORTAL_UINT, which);
  portal_write_bytes(&w, PORTAL_TEXT, from);
  portal_write_bytes(&w, PORTAL_TEXT, to);
  portal_write(&w, PORTAL_UINT, 0);
  portal_write(&w, PORTAL_LIST, 1);
  portal_write_bytes(&w, PORTAL_BYTES, calling(PORTAL_WRITER(room), 1, "@enter"));
  return w.length;
}

// ── the nodes, and the wire between them ─────────────────────────────────────

typedef struct node node;
typedef struct {
  uint32_t connection, index;
  portal_code code;
  size_t length;
  uint8_t body[96];
} outcome;

struct node {
  portals_core core;
  const char *name;
  struct {
    node *to;
    uint32_t link, who; // the link at that end, and this node's identity, as reported by the ether at that end
    bool shared;        // it carries frames for other ends too
  } links[4];
  struct {
    uint8_t id[36];
    size_t length;
    uint32_t link;
  } heard[16]; // what the core listens for: an id, on a link or on every link (0)
  int hearing;
  bool dead, shut;    // gone for good; accepts nobody
  const char *drops;  // the method at which its `allow` unexposes its name and enters another one on link 2, or NULL
  uint32_t starts[4]; // the indexes its connections count from, in turn, or 0 for a random one
  size_t started;
  portal_bytes provides; // its reply to @describe into its visits, or none: then its app fails that call with unknown
  // What the tests look at.
  outcome replies[64];
  int reply_count, opens, entered, closes, calls, bumps, refused, asked_in, checkouts, steps;
  uint32_t opened, closed, who; // `who`: the sender's identity in the latest event
  portal_code closed_with;
  char reason[32];
  // Calls that end later: each one first calls its caller back.
  struct {
    portal_ref ref;
    uint32_t asked;
    bool busy, greeting;
  } waiting[4];
  // The long random run: numbered calls, each of which must run and get its reply exactly once, in order.
  uint32_t sent, ran, got, bad, owed_from, owed_to;
  struct {
    portal_ref ref;
    uint32_t number;
  } owed[1024]; // replies that found the queue full, to be sent later
};

typedef struct {
  node *from, *to; // `from` is NULL for a frame written by hand
  uint32_t link, who;
  size_t length;
  uint8_t bytes[1600];
} packet;

static packet wire[128], corpus[128], kept, nothing;
static size_t sent, taken, longest, frames;
static node pool[192];
static size_t nodes;
static bool trace, muted;
static bool (*lose)(const packet *); // loses one frame
static bool (*keep)(const packet *); // keeps a copy of one frame
static node *quiet;                  // whose next frame `from_quiet` loses
static FILE *frames_out;
static int unheard; // an id listened for twice, released without being listened for, or a frame sent from an id not listened for

static bool contains(const packet *k, const char *word) {
  for (size_t i = 0, n = strlen(word); i + n <= k->length; i++)
    if (!memcmp(k->bytes + i, word, n)) return true;
  return false;
}

static void inject(node *from, node *to, uint32_t link, uint32_t who, const uint8_t *bytes, size_t length) {
  packet *k = &wire[sent++ % 128];
  k->from = from, k->to = to, k->link = link, k->who = who, k->length = length;
  memcpy(k->bytes, bytes, length);
}

static void record(const uint8_t *frame, size_t length) {
  if (!frames_out) return;
  for (size_t i = 0; i < length; i++) fprintf(frames_out, "%02x", frame[i]);
  fputc('\n', frames_out);
}

// Returns whether a node's core listens for an id on a link, where 0 means every link.
static bool hears(const node *n, portal_bytes id, uint32_t link) {
  for (int i = 0; i < n->hearing; i++)
    if (n->heard[i].link == link && same_bytes((portal_bytes){ n->heard[i].id, n->heard[i].length }, id)) return true;
  return false;
}

// Returns the head of a frame, read by the node's own packager, with kind 0 if it has none.
static portal_piece head_of(node *n, const uint8_t *frame, size_t length) {
  portal_reader r = { frame, frame + length };
  portal_piece head = { 0 };
  if (!getFromState(&n->core, api)->unpack(&r, &head, &n->core)) head.kind = 0;
  return head;
}

// The ether learns what the core listens for. The id is copied, because the core may reuse its memory.
static void listen_for(portal_bytes id, uint32_t link, portals_core *core) {
  node *self = getFromState(core, context);
  if (hears(self, id, link) || self->hearing == 16 || id.length > 36) {
    unheard++;
    return;
  }
  memcpy(self->heard[self->hearing].id, id.at, id.length);
  self->heard[self->hearing].length = id.length;
  self->heard[self->hearing++].link = link;
}

static void stop_listening(portal_bytes id, uint32_t link, portals_core *core) {
  node *self = getFromState(core, context);
  for (int i = 0; i < self->hearing; i++) {
    if (self->heard[i].link != link || !same_bytes((portal_bytes){ self->heard[i].id, self->heard[i].length }, id)) continue;
    self->heard[i] = self->heard[--self->hearing];
    return;
  }
  unheard++;
}

// A connection frame is sent from an id its core listens for: a name it exposes, or one of its own visits.
static void sent_from_heard(node *from, uint32_t link, const uint8_t *frame, size_t length) {
  portal_piece head = head_of(from, frame, length);
  if (head.kind == PORTAL_PIECE_HEAD && !hears(from, head.from, 0) && !hears(from, head.from, link)) unheard++;
}

static void carry(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  node *from = getFromState(core, context);
  record(frame, length);
  sent_from_heard(from, link, frame, length);
  if (muted) return;
  frames++;
  if (length > longest) longest = length;
  inject(from, from->links[link].to, from->links[link].link, from->links[link].who, frame, length);
  if (!trace) return;
  portal_reader r = { frame, frame + length };
  printf("      %-5s -> %-5s %3zu bytes  ", from->name, from->links[link].to->name, length);
  show(&r);
  printf("\n");
}

static bool allow(const portal_event *call, portals_core *core) {
  node *self = getFromState(core, context);
  bool entering = portal_is(call->method, "@enter");
  self->asked_in += entering;
  if (self->drops && portal_is(call->method, self->drops)) portal_unexpose(core, self->name), portal_open(core, "elsewhere", 2);
  return !portal_is(call->method, "secret") && !(entering && self->shut);
}

static uint32_t random32(void) {
  static uint32_t state = 2463534242u;
  state ^= state << 13, state ^= state >> 17, state ^= state << 5;
  return state;
}

// The node whose core is reading a frame: a core begins a connection it hosts only while it reads one.
static node *reading;

// The 32 bits a core asks for: first the bits that produce the planned first indexes of the connections of the node
// that is reading a frame, then the shared generator.
static uint32_t drawn(void) {
  if (reading && reading->started < 4 && reading->starts[reading->started]) return reading->starts[reading->started++] - 1;
  return random32();
}

// Random bits that are always the same, as on a device that starts with the same seed each time: every visit has the id
// 7777777777777777.
static uint32_t sevens(void) { return 7; }

// Every node's table: the library's members, the packager, and the ether of these tests.
static const portal_api wired = { .etherSend = carry, .etherListen = listen_for, .etherUnlisten = stop_listening,
                                  .allow = allow, .random = drawn, PORTAL_CBOR, PORTAL_OPERATIONS };

// The reply to `fill`: as much as one frame of the sensor holds, to its own visitor. At the default
// and the small limits, two of these do not fit in its queue together.
static uint8_t filling[PORTAL_FRAME_SIZE - 44];

// What every node's app does with a call. Which branch runs depends on the call's method.
static void act(node *self, const portal_event *event) {
  portals_core *core = &self->core;
  uint8_t room[64];
  self->calls++;
  if (portal_is(event->method, "price")) {
    portal_reply(core, &event->ref, pack_uint(PORTAL_WRITER(room), 5));
  } else if (portal_is(event->method, "bump")) { // counts how often it ran
    self->refused += !portal_reply(core, &event->ref, pack_uint(PORTAL_WRITER(room), (uint32_t)++self->bumps));
  } else if (portal_is(event->method, "echo")) {
    portal_reply(core, &event->ref, event->body);
  } else if (portal_is(event->method, "fill")) {
    portal_reply(core, &event->ref, (portal_bytes){ filling, sizeof filling });
  } else if (portal_is(event->method, "what")) { // which of this node's names was called
    portal_reply(core, &event->ref, pack_text(PORTAL_WRITER(room), event->ref.name));
  } else if (portal_is(event->method, "name")) {
    portal_reply(core, &event->ref, pack_text(PORTAL_WRITER(room), portal_bytes_of(self->name)));
  } else if (portal_is(event->method, "progress")) {
    self->steps++;
    portal_reply(core, &event->ref, PORTAL_NONE);
  } else if (portal_is(event->method, "quit")) { // leaves while the frame that carried the call is still being read
    portal_close(core, event->ref.connection);
  } else if (portal_is(event->method, "checkout") || portal_is(event->method, "greet")) {
    bool greeting = portal_is(event->method, "greet");
    size_t i = 0;
    while (i < 4 && self->waiting[i].busy) i++;
    if (i == 4) {
      portal_fail(core, &event->ref, PORTAL_FAILED, NULL);
      return;
    }
    self->checkouts += !greeting;
    self->waiting[i].ref = event->ref;
    self->waiting[i].greeting = greeting;
    self->waiting[i].asked = portal_call(core, event->ref.connection, greeting ? "name" : "progress", PORTAL_NONE);
    self->waiting[i].busy = true;
  } else if (portal_is(event->method, "@describe") && self->provides.at) { // @describe from its host into this visit
    portal_reply(core, &event->ref, self->provides);
  } else if (!portal_is(event->method, "hang")) {
    portal_fail(core, &event->ref, PORTAL_UNKNOWN, NULL);
  }
}

// What every node's app does with each event.
static void app(node *self, const portal_event *event) {
  portals_core *core = &self->core;
  uint8_t room[64];
  char words[48];
  self->who = event->who;
  if (event->type == PORTAL_OPEN) {
    if (portal_is(event->ref.name, self->name)) self->opens++, self->opened = event->ref.connection;
    else self->entered++;
  } else if (event->type == PORTAL_CLOSE) {
    self->closes++, self->closed = event->ref.connection, self->closed_with = event->code;
    snprintf(self->reason, sizeof self->reason, "%.*s", (int)event->body.length, event->body.at ? (const char *)event->body.at : "");
  } else if (event->type == PORTAL_REPLY) {
    outcome *o = &self->replies[self->reply_count++ % 64];
    *o = (outcome){ event->ref.connection, event->ref.index, event->code, event->body.length < 96 ? event->body.length : 96, { 0 } };
    if (o->length) memcpy(o->body, event->body.at, o->length);
    for (size_t i = 0; i < 4; i++) { // is it the reply to the call back that one of this node's callers waits for
      if (!self->waiting[i].busy || self->waiting[i].ref.connection != event->ref.connection || self->waiting[i].asked != event->ref.index) continue;
      self->waiting[i].busy = false;
      portal_bytes name = as_text(event->body);
      snprintf(words, sizeof words, "hello %.*s", (int)name.length, name.at ? (const char *)name.at : "");
      portal_reply(core, &self->waiting[i].ref,
                   self->waiting[i].greeting ? pack_text(PORTAL_WRITER(room), portal_bytes_of(words))
                                             : pack_pair(PORTAL_WRITER(room), "order", PORTAL_NONE, 7001));
    }
  } else {
    act(self, event);
  }
}

// On a link shared with other ends, only a frame addressed to an id the core listens for gets through.
static void deliver(const packet *k) {
  if (!k->to || k->to->dead) return;
  if (k->to->links[k->link].shared) {
    portal_piece head = head_of(k->to, k->bytes, k->length);
    if (!head.kind || (!hears(k->to, head.to, 0) && !hears(k->to, head.to, k->link))) return;
  }
  portal_arrival arrival = portal_arrive(k->link, k->who, k->bytes, k->length);
  reading = k->to;
  for (portal_event event; portal_next(&k->to->core, &arrival, &event);) app(k->to, &event);
  reading = NULL;
}

static void pass(const packet *k) {
  if (keep && keep(k)) kept = *k, keep = NULL;
  if (lose && lose(k)) {
    lose = NULL;
    if (trace) printf("      (that frame to %s was lost)\n", k->to->name);
    return;
  }
  deliver(k);
}

// Carries frames until nobody has anything to send. Cores that never stop responding to each other end
// the tests with a failure.
static void run(void) {
  for (size_t carried = 0;; carried++) {
    for (size_t i = 0; i < nodes; i++)
      if (!pool[i].dead) portal_flush(&pool[i].core);
    if (taken == sent) return;
    if (carried == 100000) {
      printf("  FAIL  the frames never went quiet\n---\nFAIL\n");
      exit(1);
    }
    pass(&wire[taken++ % 128]);
  }
}

// Delivers the frames on the wire, in order, without flushing any core in between.
static void hand(void) {
  while (taken < sent) pass(&wire[taken++ % 128]);
}

// A frame written by hand arrives at a node on its link 1, and is read immediately.
static void arrive(node *to, const uint8_t *bytes, size_t length) {
  static packet k;
  k.from = NULL, k.to = to, k.link = 1, k.who = 0, k.length = length;
  memcpy(k.bytes, bytes, length);
  deliver(&k);
}

static node *make(const char *name) {
  if (nodes == sizeof pool / sizeof *pool) {
    printf("  FAIL  the pool has too few nodes\n---\nFAIL\n");
    exit(1);
  }
  node *n = &pool[nodes++];
  n->name = name;
  setInState(&n->core, api, &wired);
  setInState(&n->core, context, n);
  return n;
}

// Joins two nodes. `who` is the first node's identity, as reported by the ether of the second.
static void join(node *one, uint32_t link, node *other, uint32_t other_link, uint32_t who) {
  one->links[link].to = other, one->links[link].link = other_link, one->links[link].who = who;
  other->links[other_link].to = one, other->links[other_link].link = link, other->links[other_link].who = 0;
}

static outcome *reply_to(node *n, uint32_t connection, uint32_t index) { // the latest one
  for (int i = n->reply_count; i-- > 0 && i >= n->reply_count - 64;)
    if (n->replies[i % 64].connection == connection && n->replies[i % 64].index == index) return &n->replies[i % 64];
  return NULL;
}
static bool replied(node *n, uint32_t connection, uint32_t index, portal_code code) {
  outcome *o = reply_to(n, connection, index);
  return o && o->code == code;
}
static portal_bytes body_of(node *n, uint32_t connection, uint32_t index) {
  outcome *o = reply_to(n, connection, index);
  return o ? (portal_bytes){ o->body, o->length } : PORTAL_NONE;
}
static bool says(node *n, uint32_t connection, uint32_t index, const char *words) {
  return replied(n, connection, index, PORTAL_OK) && portal_is(as_text(body_of(n, connection, index)), words);
}
static portal_connection *place(node *n, uint32_t connection) {
  return &getFromState(&n->core, connections)[(connection & 255) - 1];
}
static portal_bytes id_in(node *n, uint32_t connection) { // the visitor's id that a connection holds
  return (portal_bytes){ (const uint8_t *)getFromState(place(n, connection), id), getFromState(place(n, connection), id_length) };
}

// ── frames read back ─────────────────────────────────────────────────────────

typedef struct {
  uint32_t which, sync, code, count; // sync and count for a connection frame, code for the ended one
  portal_bytes from, to;
  portal_reader entries;
} seen;

static seen seen_of(const packet *k) {
  seen s = { 0, 0, 0, 0, PORTAL_NONE, PORTAL_NONE, { NULL, NULL } };
  portal_reader r = { k->bytes, k->bytes + k->length };
  portal_read(&r, PORTAL_LIST);
  s.which = portal_read(&r, PORTAL_UINT);
  s.from = portal_read_bytes(&r, PORTAL_TEXT);
  s.to = portal_read_bytes(&r, PORTAL_TEXT);
  if (s.which == 3) {
    s.code = portal_read(&r, PORTAL_UINT);
  } else {
    s.sync = portal_read(&r, PORTAL_UINT);
    s.count = portal_read(&r, PORTAL_LIST);
  }
  s.entries = r;
  return s;
}

typedef struct {
  uint32_t index, reply, code; // index 0 means there is no such entry
  portal_bytes name, body;
} entry;

// Returns the n-th entry of a connection frame.
static entry entry_of(const packet *k, uint32_t n) {
  entry e = { 0, 0, 0, PORTAL_NONE, PORTAL_NONE };
  seen s = seen_of(k);
  if (n >= s.count) return e;
  for (uint32_t i = 0; i < n; i++) portal_read_bytes(&s.entries, PORTAL_BYTES);
  portal_reader in = portal_reader_of(portal_read_bytes(&s.entries, PORTAL_BYTES));
  uint32_t items = portal_read(&in, PORTAL_LIST);
  e.index = portal_read(&in, PORTAL_UINT);
  if (in.at && in.at < in.end && *in.at >> 5 == PORTAL_TEXT) {
    e.name = portal_read_bytes(&in, PORTAL_TEXT);
    e.body = items > 2 ? portal_read_bytes(&in, PORTAL_BYTES) : PORTAL_NONE;
  } else {
    e.reply = portal_read(&in, PORTAL_UINT);
    e.code = portal_read(&in, PORTAL_UINT);
    e.body = items > 3 ? portal_read_bytes(&in, e.code ? PORTAL_TEXT : PORTAL_BYTES) : PORTAL_NONE;
  }
  if (!in.at) e.index = 0;
  return e;
}

// Returns the first frame that a node sent since a point on the wire.
static const packet *from_since(size_t since, const node *from) {
  for (size_t i = since; i < sent; i++)
    if (wire[i % 128].from == from) return &wire[i % 128];
  return &nothing;
}

static size_t count_since(size_t since, const node *from) {
  size_t count = 0;
  for (size_t i = since; i < sent; i++) count += wire[i % 128].from == from;
  return count;
}

// Returns what a node sent since a point on the wire: the code of each ended frame, and nothing for a
// connection frame, joined with commas.
static const char *said(size_t since, const node *from) {
  static const char *const names[] = { "value", "denied", "unknown", "failed", "gone", "timeout" };
  static char text[256];
  text[0] = 0;
  for (size_t i = since, first = 1; i < sent; i++) {
    if (wire[i % 128].from != from) continue;
    seen s = seen_of(&wire[i % 128]);
    if (!first) strcat(text, ",");
    first = 0;
    if (s.which == 3) strcat(text, s.code < 6 ? names[s.code] : "?");
  }
  return text;
}

// Returns the entry that replies to `reply`, in a frame sent to `to` since a point on the wire.
static entry reply_in(size_t since, const char *to, uint32_t reply) {
  for (size_t i = since; i < sent; i++) {
    seen s = seen_of(&wire[i % 128]);
    for (uint32_t n = 0; s.which == 0 && portal_is(s.to, to) && n < s.count; n++)
      if (entry_of(&wire[i % 128], n).reply == reply) return entry_of(&wire[i % 128], n);
  }
  return (entry){ 0, 0, 0, PORTAL_NONE, PORTAL_NONE };
}

// Returns the same connection frame with only its first `count` entries.
static packet cut(const packet *k, uint32_t count) {
  packet c = *k;
  seen s = seen_of(k);
  portal_writer w = PORTAL_WRITER(c.bytes);
  portal_write(&w, PORTAL_LIST, 5);
  portal_write(&w, PORTAL_UINT, 0);
  portal_write_bytes(&w, PORTAL_TEXT, s.from);
  portal_write_bytes(&w, PORTAL_TEXT, s.to);
  portal_write(&w, PORTAL_UINT, s.sync);
  portal_write(&w, PORTAL_LIST, count);
  for (uint32_t i = 0; i < count; i++) portal_write_bytes(&w, PORTAL_BYTES, portal_read_bytes(&s.entries, PORTAL_BYTES));
  c.length = w.length;
  return c;
}

// ── the sensor of part 3 ─────────────────────────────────────────────────────

static uint8_t sensor_about[64];
static portal_bytes sensor_description; // its reply to @describe

// "sensor", exposed on its own node, joined to a visitor on link 1. Its connections count from
// `first`, then from `second` (0 means a random number).
static node *sensor(node *visitor, uint32_t first, uint32_t second) {
  node *s = make("sensor");
  s->starts[0] = first, s->starts[1] = second;
  portal_expose(&s->core, "sensor", "a gauge", PORTAL_NO_ACTIONS, NULL);
  join(visitor, 1, s, 1, 0);
  return s;
}

// The sensor stops, and a freshly started one takes its place on the visitor's link.
static node *restart(node *old, node *visitor, uint32_t first) {
  old->dead = true;
  return sensor(visitor, first, 0);
}

typedef struct {
  node *v, *s;
  uint32_t key; // the visitor's connection
} pair;

// A visitor enters a sensor and bumps it once, with everything acknowledged.
static pair bump(node *v, node *s) {
  pair p = { v, s, portal_open(&v->core, "sensor", 1) };
  portal_call(&v->core, p.key, "bump", PORTAL_NONE);
  run();
  return p;
}

// The same with a sensor that counts from 50000: it has sent 50000, the reply to @enter, and 50001, the reply to the bump.
static pair bumped(void) {
  node *v = make("v");
  return bump(v, sensor(v, 50000, 0));
}

// Writes the visitor's frame with `sync`, carrying the call to `bump` as entry 3.
static size_t after(portal_writer w, pair p, uint32_t sync) {
  uint8_t e[32];
  return written(w, id_in(p.v, p.key), portal_bytes_of("sensor"), sync, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e), 3, "bump") });
}

static bool from_quiet(const packet *k) { return k->from == quiet; }

// The three kinds of connection frame in an exchange: one with a call, one with a reply, and one with only a sync.
static bool with_call(const packet *k) { return entry_of(k, 0).name.at; }
static bool with_reply(const packet *k) { return entry_of(k, 0).reply; }
static bool with_sync(const packet *k) { return seen_of(k).which == 0 && !seen_of(k).count; }

// ── the long random run: its own air, where frames get lost, duplicated and reordered ──

typedef struct {
  node *to;
  uint32_t link, who;
  size_t length;
  uint8_t bytes[PORTAL_FRAME_SIZE];
} flying;
static flying air[32];
static size_t in_air, flown, lost, doubled;

static void fly(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  node *from = getFromState(core, context);
  record(frame, length);
  sent_from_heard(from, link, frame, length);
  if (in_air == 32) return; // no room in the air: as good as lost
  flying *k = &air[in_air++];
  k->to = from->links[link].to, k->link = from->links[link].link, k->who = from->links[link].who, k->length = length;
  memcpy(k->bytes, frame, length);
}

static const portal_api airborne = { .etherSend = fly, .etherListen = listen_for, .etherUnlisten = stop_listening,
                                     .allow = allow, .random = drawn, PORTAL_CBOR, PORTAL_OPERATIONS };

// Sends the owed replies, oldest first, for as long as the queue accepts them.
static void settle(node *self) {
  uint8_t room[64];
  while (self->owed_from != self->owed_to) {
    if (!portal_reply(&self->core, &self->owed[self->owed_from % 1024].ref, pack_uint(PORTAL_WRITER(room), self->owed[self->owed_from % 1024].number))) return;
    self->owed_from++;
  }
}

static void land(const flying *k) {
  flown++;
  portal_arrival arrival = portal_arrive(k->link, k->who, k->bytes, k->length);
  for (portal_event event; portal_next(&k->to->core, &arrival, &event);) {
    node *self = k->to;
    if (event.type == PORTAL_OPEN) {
      self->opened = event.ref.connection;
    } else if (event.type == PORTAL_CLOSE) {
      self->bad++;
    } else if (event.type == PORTAL_REPLY) {
      self->bad += event.code != PORTAL_OK || as_uint(event.body) != ++self->got;
    } else { // a numbered call: it must carry the next number
      self->bad += as_uint(event.body) != ++self->ran || self->owed_to - self->owed_from == 1024;
      self->owed[self->owed_to % 1024].ref = event.ref;
      self->owed[self->owed_to++ % 1024].number = self->ran;
    }
  }
}

static bool loses_order(const packet *k) { return contains(k, "order"); }
static bool keeps_checkout(const packet *k) { return contains(k, "checkout"); }
static bool keeps_over(const packet *k) { return k->length > 1 && k->bytes[1] == 3; }

// ── the scope ────────────────────────────────────────────────────────────────

// A feature that replaces `push`: a call is refused while three entries of this side are waiting. Anything else
// goes to the push it replaced, in the table it was set over.
static const portal_api *under;
static int pushes; // how often the feature was called

static bool patient(portal_connection *c, portal_event *event, portal_bytes method, uint32_t reply, portal_code code, portal_bytes body,
                    portals_core *core) {
  pushes++;
  if (method.at && getFromState(c, count) >= 3) return false;
  return under->push(c, event, method, reply, code, body, core);
}

// A packager that adds an item of `padding` bytes to each connection frame, after the entries, where a receiver ignores
// it. The entries get the room of a frame that is smaller by those bytes. The ended frame is as the library packs it.
static size_t padding;

static bool padded(portal_writer *into, const portal_piece *piece, portals_core *core) {
  static const uint8_t none[PORTAL_FRAME_SIZE];
  portal_cbor_pack(into, piece, core);
  if (piece->kind == PORTAL_PIECE_HEAD && into->capacity) into->bytes[0]++; // a list of 6 items
  if (piece->kind == PORTAL_PIECE_FOOT) portal_write_bytes(into, PORTAL_BYTES, (portal_bytes){ none, padding });
  return into->length <= into->capacity;
}

// ── the actions ──────────────────────────────────────────────────────────────

// What the actions of "lamp" saw: how often they ran, the pointer the latest one received and the sender's
// identity, as reported by the ether, how often `tally` ran, and the call that `later` keeps, to end it itself.
static struct {
  int runs, tallies;
  const void *context;
  uint32_t who;
  portal_ref later;
} acted;
static node *lamp;                        // the node that exposes "lamp"
static uint8_t plenty[PORTAL_FRAME_SIZE]; // the bytes of answers that are too large

static void ran(const portal_event *call, const void *context) {
  acted.runs++, acted.context = context, acted.who = call->who;
}
static portal_code pricing(const portal_event *call, portal_writer *answer, const void *context) {
  ran(call, context);
  portal_write(answer, PORTAL_UINT, 5);
  return PORTAL_OK;
}
static portal_code refusing(const portal_event *call, portal_writer *answer, const void *context) {
  ran(call, context);
  portal_write_text(answer, "not now");
  return PORTAL_DENIED;
}
static portal_code tallying(const portal_event *call, portal_writer *answer, const void *context) {
  ran(call, context);
  portal_write(answer, PORTAL_UINT, (uint32_t)++acted.tallies);
  return PORTAL_OK;
}
// Answers that are too large: one larger than the core's buffer, and one that fits in it but not in a frame.
static portal_code overflowing(const portal_event *call, portal_writer *answer, const void *context) {
  ran(call, context);
  portal_write_bytes(answer, PORTAL_BYTES, (portal_bytes){ plenty, sizeof plenty });
  return PORTAL_OK;
}
static portal_code outgrowing(const portal_event *call, portal_writer *answer, const void *context) {
  ran(call, context);
  portal_write_bytes(answer, PORTAL_BYTES, (portal_bytes){ plenty, sizeof plenty - 8 });
  return PORTAL_OK;
}
// Ends its call later, with the app's reply.
static portal_code deferring(const portal_event *call, portal_writer *answer, const void *context) {
  (void)answer;
  ran(call, context);
  acted.later = call->ref;
  return PORTAL_LATER;
}
// Calls its visitor back to ask for its name, and ends later: the node's app replies "hello" and the name, as for `greet`.
static portal_code greeting(const portal_event *call, portal_writer *answer, const void *context) {
  (void)answer;
  ran(call, context);
  lamp->waiting[0].ref = call->ref;
  lamp->waiting[0].greeting = lamp->waiting[0].busy = true;
  lamp->waiting[0].asked = portal_call(&lamp->core, call->ref.connection, "name", PORTAL_NONE);
  return PORTAL_LATER;
}
// Calls its visitor back with `progress` until at most 40 bytes of the queue are left, then writes an answer that
// needs more than that and fits in a frame.
static portal_code crowding(const portal_event *call, portal_writer *answer, const void *context) {
  const portal_connection *c = place(lamp, call->ref.connection);
  ran(call, context);
  while (sizeof getFromState(c, queue) - getFromState(c, length) > 40 && portal_call(&lamp->core, call->ref.connection, "progress", PORTAL_NONE))
    continue;
  portal_write_bytes(answer, PORTAL_BYTES, (portal_bytes){ plenty, 40 });
  return PORTAL_OK;
}
// Calls its visitor back with `progress`: once with its own payload, then with none until `portal_call` returns 0. Then it
// ends the call that `later` left, with no value, and keeps whether that reply was queued. Its own value is 5.
static bool ended_later;
static portal_code flooding(const portal_event *call, portal_writer *answer, const void *context) {
  portal_call(&lamp->core, call->ref.connection, "progress", call->body);
  while (portal_call(&lamp->core, call->ref.connection, "progress", PORTAL_NONE)) continue;
  ended_later = portal_reply(&lamp->core, &acted.later, PORTAL_NONE);
  return pricing(call, answer, context);
}
static const portal_action lamp_actions[] = { { "price", pricing },     { "refuse", refusing },   { "tally", tallying },
                                              { "overflow", overflowing }, { "outgrow", outgrowing }, { "later", deferring },
                                              { "greet", greeting },   { "crowd", crowding },     { "flood", flooding } };
// The names of a sensor's actions, for what @describe reports about them.
static const portal_action sensor_actions[] = { { "read", pricing }, { "echo", pricing }, { "ask", pricing }, { "bump", pricing },
                                                { "close", pricing } };

static bool says_no(const void *context) {
  acted.context = context;
  return false;
}
static bool keeps_tally(const packet *k) { return contains(k, "tally"); }

// Returns the reply to @describe for a name a node exposes, asked through the node's table with a connection made for it.
static portal_bytes describing(node *n, const char *name) {
  static portal_connection c;
  setInState(&c, hosted, true);
  setInState(&c, name, portal_bytes_of(name));
  portal_event asked = { PORTAL_CALL, { 0, 1, portal_bytes_of(name) }, 0, portal_bytes_of("@describe"), PORTAL_OK, PORTAL_NONE };
  bool answered = getFromState(&n->core, api)->decide(&c, &asked, &n->core);
  return answered && asked.code == PORTAL_OK ? asked.body : PORTAL_NONE;
}

// Returns whether a node's core listens for the names it exposes and its own open visits, and nothing else.
static bool listens_right(node *n) {
  portals_core *core = &n->core;
  int open = 0;
  bool right = true;
  for (size_t i = 0; i < PORTAL_MAX_EXPOSED; i++) {
    const char *name = getFromState(&getFromState(core, exposed)[i], name);
    if (name) open++, right = right && hears(n, portal_bytes_of(name), 0);
  }
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (!getFromState(c, handle) || getFromState(c, hosted)) continue;
    open++;
    right = right && hears(n, (portal_bytes){ (const uint8_t *)getFromState(c, id), getFromState(c, id_length) }, getFromState(c, link));
  }
  return right && n->hearing == open;
}

// Counts the connections a node's core holds on a link; with `waiting`, only those that have not opened yet.
static int held_on(node *n, uint32_t link, bool waiting) {
  int count = 0;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *c = &getFromState(&n->core, connections)[i];
    count += getFromState(c, handle) && getFromState(c, link) == link && (!waiting || !getFromState(c, opened));
  }
  return count;
}

// What portal_link_ended reports: how many closes, and the first four of them.
static portal_event closes_told[4];
static int told_count;

static void tell_close(const portal_event *event, portals_core *core) {
  (void)core;
  if (told_count < 4) closes_told[told_count] = *event;
  told_count++;
}
// The same, and at each close the node enters "hub" again on link 1, as an application that wants its visit back
// would: up to twice, so that a loop that also went on to the new visits would still end.
static void tell_close_and_enter(const portal_event *event, portals_core *core) {
  tell_close(event, core);
  if (told_count <= 2) portal_open(core, "hub", 1);
}

int main(void) {
  uint8_t room[64], about[64], raw[512], e1[64], e2[64], e3[64];
  uint32_t a, b, c, d;
  const char *out = getenv("FRAMES_OUT");
  if (out && !(frames_out = fopen(out, "a"))) return 2;
  sensor_description = described(PORTAL_WRITER(sensor_about), "sensor", "a gauge");
  memset(filling, 0x65, sizeof filling); // a byte string, as a value
  filling[0] = 0x59, filling[1] = (uint8_t)((sizeof filling - 3) >> 8), filling[2] = (uint8_t)(sizeof filling - 3);

  printf("limits: %d exposed, %d connections, queue %d, frame %d, id %d; one core is %zu bytes here\n", PORTAL_MAX_EXPOSED,
         PORTAL_MAX_CONNECTIONS, PORTAL_QUEUE_SIZE, PORTAL_FRAME_SIZE, PORTAL_ID_SIZE, sizeof(portals_core));

  // ── 1. One visitor and one exposed name ──
  printf("1. one visitor and one exposed name\n");
  node *shop = make("shop"), *alice = make("alice");
  join(alice, 1, shop, 1, 7);
  portal_bytes description = described(PORTAL_WRITER(about), "shop", "a shop");
  portal_expose(&shop->core, "shop", "a shop", PORTAL_NO_ACTIONS, NULL);

  // Describing: the visitor enters, asks and leaves.
  uint32_t visit = portal_open(&alice->core, "shop", 1);
  check("exposing listens for the name on every link, and entering for my new id on its link, before a frame leaves",
        hears(shop, portal_bytes_of("shop"), 0) && hears(alice, id_in(alice, visit), 1) && alice->hearing == 1 && sent == 0);
  a = portal_call(&alice->core, visit, "@describe", PORTAL_NONE);
  run();
  check("describe gives what the name was exposed with", replied(alice, visit, a, PORTAL_OK) && same_bytes(body_of(alice, visit, a), description));
  portal_close(&alice->core, visit);
  run();
  bool let_go = !hears(alice, id_in(alice, visit), 1) && alice->hearing == 0; // before its slot is reused
  check("describing enters and leaves: the host saw one visitor come and go",
        shop->opens == 1 && shop->closes == 1 && shop->closed == shop->opened && alice->closes == 0);

  // A script that writes its frames by hand: it enters, sends two calls in one frame, and leaves.
  // Alice's link also carries frames for other ends, so the host's replies to the script pass her by.
  alice->links[1].shared = true;
  size_t since = sent;
  inject(NULL, shop, 1, 7, raw,
         written(PORTAL_WRITER(raw), portal_bytes_of("script"), portal_bytes_of("shop"), 0, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 1, "@enter") }));
  run();
  uint32_t first = reply_in(since, "script", 1).index;
  inject(NULL, shop, 1, 7, raw,
         written(PORTAL_WRITER(raw), portal_bytes_of("script"), portal_bytes_of("shop"), first, 2,
                 (portal_bytes[]){ calling(PORTAL_WRITER(e1), 2, "price"), calling(PORTAL_WRITER(e2), 3, "secret") }));
  run();
  inject(NULL, shop, 1, 7, raw, ending(PORTAL_WRITER(raw), portal_bytes_of("script"), portal_bytes_of("shop"), PORTAL_GONE, "left"));
  run();
  alice->links[1].shared = false;
  entry price = reply_in(since, "script", 2), secret = reply_in(since, "script", 3);
  check("a script that enters by hand gets the value of its call", first > 1 && price.index == first + 1 && !price.code && as_uint(price.body) == 5);
  check("its call that is not allowed is replied to with denied", secret.index && secret.code == PORTAL_DENIED);

  // Entering, and replying to the host's calls back during the visit.
  int visits = shop->opens;
  visit = portal_open(&alice->core, "shop", 1);
  a = portal_call(&alice->core, visit, "price", PORTAL_NONE);
  run();
  check("a call made before @enter is replied to waits behind it, and ends with its value", a && as_uint(body_of(alice, visit, a)) == 5);
  check("both sides were told once that it opened", shop->opens == visits + 1 && alice->entered == 2);

  printf("    the wire for one checkout, with the reply lost once:\n");
  trace = true, lose = loses_order, keep = keeps_checkout;
  a = portal_call(&alice->core, visit, "checkout", pack_text(PORTAL_WRITER(room), portal_bytes_of("tok_81")));
  run();
  check("the call back ran on the visiting side", alice->steps == 1);
  check("the reply was lost, so the call is still waiting", !reply_to(alice, visit, a));
  portal_tick(&shop->core);
  run();
  check("after the repeat the call ends with its value", replied(alice, visit, a, PORTAL_OK) && pair_number(body_of(alice, visit, a)) == 7001);
  inject(kept.from, kept.to, kept.link, kept.who, kept.bytes, kept.length); // the frame that carried the call, once more, late
  run();
  trace = false;
  check("checkout ran once, however often its call arrived", shop->checkouts == 1);

  a = portal_call(&alice->core, visit, "secret", PORTAL_NONE);
  b = portal_call(&alice->core, visit, "nothing", PORTAL_NONE);
  c = portal_call(&alice->core, visit, "hang", PORTAL_NONE);
  run();
  check("a method that is not allowed ends with denied", replied(alice, visit, a, PORTAL_DENIED));
  check("a method that does not exist ends with unknown", replied(alice, visit, b, PORTAL_UNKNOWN));
  check("a call that gets no answer stays open, for the app to time out", !reply_to(alice, visit, c));

  keep = keeps_over;
  inject(NULL, shop, 1, 7, raw,
         written(PORTAL_WRITER(raw), portal_bytes_of("stranger"), portal_bytes_of("shop"), 0, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 1, "price") }));
  run();
  seen over = seen_of(&kept);
  check("a frame of a connection the host does not know is answered with gone", !keep && portal_is(over.to, "stranger") && over.code == PORTAL_GONE);

  d = (uint32_t)shop->checkouts; // a frame that the connection would accept, but under another sign-in
  inject(NULL, shop, 1, 99, raw,
         written(PORTAL_WRITER(raw), id_in(alice, visit), portal_bytes_of("shop"), getFromState(place(shop, shop->opened), next) - 1, 1,
                 (portal_bytes[]){ calling(PORTAL_WRITER(e1), getFromState(place(alice, visit), next), "checkout") }));
  run();
  a = portal_call(&alice->core, visit, "price", PORTAL_NONE);
  run();
  check("a frame with the right id under another sign-in changes nothing", (uint32_t)shop->checkouts == d && as_uint(body_of(alice, visit, a)) == 5);

  int closes = shop->closes;
  portal_close(&alice->core, visit);
  run();
  check("the exposed side was told when the visitor left", shop->closes == closes + 1 && shop->closed == shop->opened && !strcmp(shop->reason, "left"));
  check("a call after leaving is not taken", !portal_call(&alice->core, visit, "price", PORTAL_NONE));

  visit = portal_open(&alice->core, "shop", 1);
  a = portal_call(&alice->core, visit, "price", PORTAL_NONE);
  run();
  portal_unexpose(&shop->core, "shop");
  run();
  check("a visitor is told when the exposed side closes",
        as_uint(body_of(alice, visit, a)) == 5 && alice->closes == 1 && alice->closed == visit && !strcmp(alice->reason, "closed") &&
          !portal_call(&alice->core, visit, "price", PORTAL_NONE));
  check("a visit of mine that ends, by leaving or because the host closed, stops listening for its id, and unexposing for the name",
        let_go && !hears(alice, id_in(alice, visit), 1) && alice->hearing == 0 && shop->hearing == 0);

  // ── 2. More than one of everything ──
  printf("2. more than one of everything\n");
  node *alpha = make("alpha"), *beta = make("beta");
  join(alpha, 1, beta, 1, 0);
  portal_expose(&alpha->core, "alpha", "an alpha", PORTAL_NO_ACTIONS, NULL);
  portal_expose(&beta->core, "beta", "a beta", PORTAL_NO_ACTIONS, NULL);
  uint32_t into_beta = portal_open(&alpha->core, "beta", 1), into_alpha = portal_open(&beta->core, "alpha", 1);
  a = portal_call(&alpha->core, into_beta, "name", PORTAL_NONE);
  b = portal_call(&beta->core, into_alpha, "name", PORTAL_NONE);
  c = portal_call(&beta->core, into_alpha, "greet", PORTAL_NONE);
  run();
  check("each side enters what the other exposes, on the same link", says(alpha, into_beta, a, "beta") && says(beta, into_alpha, b, "alpha"));
  check("a call back still reaches the right side when both are entered", says(beta, into_alpha, c, "hello beta"));
  check("each exposed side saw its one visitor", alpha->opens == 1 && beta->opens == 1 && alpha->entered == 1 && beta->entered == 1);

  node *host = make("host"), *eve = make("eve"), *bob = make("bob");
  join(eve, 1, host, 1, 1);
  join(bob, 1, host, 2, 2);
  uint8_t about_chat[64];
  portal_bytes about_shop = described(PORTAL_WRITER(about), "shop", "a shop"), chat_about = described(PORTAL_WRITER(about_chat), "chat", "a chat");
  portal_expose(&host->core, "shop", "a shop", PORTAL_NO_ACTIONS, NULL);
  portal_expose(&host->core, "chat", "a chat", PORTAL_NO_ACTIONS, NULL);
  uint32_t in_shop = portal_open(&eve->core, "shop", 1);
  run();
  uint32_t in_chat = portal_open(&eve->core, "chat", 1);
  a = portal_call(&eve->core, in_shop, "what", PORTAL_NONE);
  b = portal_call(&eve->core, in_chat, "what", PORTAL_NONE);
  c = portal_call(&eve->core, in_shop, "@describe", PORTAL_NONE);
  d = portal_call(&eve->core, in_chat, "@describe", PORTAL_NONE);
  run();
  check("two names on one core answer for themselves", says(eve, in_shop, a, "shop") && says(eve, in_chat, b, "chat"));
  check("describing picks the right name",
        replied(eve, in_shop, c, PORTAL_OK) && same_bytes(body_of(eve, in_shop, c), about_shop) && same_bytes(body_of(eve, in_chat, d), chat_about));

  uint32_t bobs = portal_open(&bob->core, "shop", 1);
  a = portal_call(&eve->core, in_shop, "greet", PORTAL_NONE);
  b = portal_call(&bob->core, bobs, "greet", PORTAL_NONE);
  c = portal_call(&eve->core, in_shop, "greet", PORTAL_NONE);
  d = portal_call(&bob->core, bobs, "greet", PORTAL_NONE);
  run();
  check("two visitors at once each get their own answers",
        says(eve, in_shop, a, "hello eve") && says(bob, bobs, b, "hello bob") && says(eve, in_shop, c, "hello eve") && says(bob, bobs, d, "hello bob"));
  check("the two visitors came with different ids", !same_bytes(id_in(eve, in_shop), id_in(bob, bobs)));

  uint32_t second = portal_open(&eve->core, "shop", 1);
  run();
  a = portal_call(&eve->core, in_shop, "echo", pack_uint(PORTAL_WRITER(room), 1));
  b = portal_call(&eve->core, second, "echo", pack_uint(PORTAL_WRITER(about), 2));
  run();
  check("two opens of one name get two ids and do not mix",
        second && second != in_shop && !same_bytes(id_in(eve, in_shop), id_in(eve, second)) && as_uint(body_of(eve, in_shop, a)) == 1 &&
          as_uint(body_of(eve, second, b)) == 2);
  portal_close(&eve->core, in_shop);
  run();
  b = portal_call(&eve->core, second, "echo", pack_uint(PORTAL_WRITER(room), 3));
  run();
  check("closing one leaves the other working", as_uint(body_of(eve, second, b)) == 3);

  // ── 3. The rules of version 1 ──
  printf("3. the rules of version 1\n");
  {
    // a. The host restarts, and the visitor resends its unacknowledged call.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    uint32_t key = portal_open(&v->core, "sensor", 1);
    run();
    portal_call(&v->core, key, "bump", PORTAL_NONE);
    quiet = s, lose = from_quiet; // bump runs, and its reply is lost
    run();
    node *again = restart(s, v, 100);
    since = sent;
    portal_tick(&v->core);
    run();
    check("a. the host restarts and the call is said again: gone",
          !strcmp(said(since, again), "gone") && v->closes == 1 && v->closed == key && v->closed_with == PORTAL_GONE);
    check("a. bump ran once", s->bumps + again->bumps == 1);
  }
  {
    // b. As in a, and a copy of the first frame arrives after the restart, before the call is resent.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    since = sent;
    uint32_t key = portal_open(&v->core, "sensor", 1);
    run();
    packet late = *from_since(since, v);
    portal_call(&v->core, key, "bump", PORTAL_NONE);
    quiet = s, lose = from_quiet;
    run();
    node *again = restart(s, v, 100);
    inject(v, again, 1, 0, late.bytes, late.length); // it begins a connection that counts from 100
    quiet = again, lose = from_quiet;                // and its reply goes nowhere
    run();
    since = sent;
    portal_tick(&v->core);
    run();
    check("b. a late copy of the first frame after the restart: still gone", !strcmp(said(since, again), "gone") && v->closed_with == PORTAL_GONE);
    check("b. bump ran once", s->bumps + again->bumps == 1);
    check("b. the connection that the late copy began never opened", again->opens == 0 && again->closes == 0);
  }
  {
    // c. Enter, one call, leave. Then the same three frames arrive once more.
    node *v = make("v"), *s = sensor(v, 50000, 100);
    since = sent;
    uint32_t key = portal_open(&v->core, "sensor", 1);
    run();
    packet enter = *from_since(since, v);
    since = sent;
    portal_call(&v->core, key, "bump", PORTAL_NONE);
    run();
    packet call = *from_since(since, v);
    since = sent;
    portal_close(&v->core, key);
    packet left = *from_since(since, v);
    run();
    since = sent;
    deliver(&enter), deliver(&call), deliver(&left);
    check("c. enter, call, leave, and the three frames once more: bump ran once", s->bumps == 1 && !strcmp(said(since, s), "gone"));
    taken = sent;
  }
  {
    // d. As in b, with nothing left to acknowledge. Then the visitor makes a new call.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    since = sent;
    uint32_t key = portal_open(&v->core, "sensor", 1);
    run();
    packet late = *from_since(since, v);
    portal_call(&v->core, key, "bump", PORTAL_NONE);
    run(); // the call, its reply, and the frames that acknowledge them
    node *again = restart(s, v, 100);
    inject(v, again, 1, 0, late.bytes, late.length);
    quiet = again, lose = from_quiet;
    run();
    since = sent;
    portal_call(&v->core, key, "bump", PORTAL_NONE);
    run();
    check("d. a new call after the restart and the late first frame: gone",
          !strcmp(said(since, again), "gone") && v->closed_with == PORTAL_GONE && s->bumps + again->bumps == 1);
  }
  {
    // Rule 5: from which sync the host accepts entries.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    uint32_t key = portal_open(&v->core, "sensor", 1);
    portal_flush(&v->core);
    hand(); // the visitor's first frame
    int at_beginning = s->opens;
    portal_flush(&s->core);
    hand(); // the reply to @enter
    portal_call(&v->core, key, "bump", PORTAL_NONE);
    portal_flush(&v->core);
    hand(); // the visitor's frame that acknowledges the host's index, with the call
    check("the host counts from its random first index, and the visitor takes the reply to @enter whatever its index",
          getFromState(place(v, key), sync) == 50000);
    check("the host's connection opens at the first frame that passes rule 5, not at the beginning", at_beginning == 0 && s->opens == 1);
    run();

    pair one = bumped();
    since = sent;
    arrive(one.s, raw, after(PORTAL_WRITER(raw), one, 49999));
    bool below = !strcmp(said(since, one.s), "gone") && one.s->closes == 1;
    since = sent;
    arrive(one.s, raw, after(PORTAL_WRITER(raw), one, 50001)); // a frame that the connection would have accepted
    check("a sync below the first index is answered gone, and the connection is forgotten",
          below && !strcmp(said(since, one.s), "gone") && one.s->bumps == 1);
    taken = sent;

    pair two = bumped();
    since = sent;
    arrive(two.s, raw, after(PORTAL_WRITER(raw), two, 50002));
    check("a sync above the last index sent is answered gone", !strcmp(said(since, two.s), "gone") && two.s->bumps == 1);
    taken = sent;

    pair three = bumped();
    arrive(three.s, raw, after(PORTAL_WRITER(raw), three, 0));
    since = sent;
    portal_flush(&three.s->core);
    check("from sync 0 the host takes nothing, and says where it stands",
          three.s->bumps == 1 && count_since(since, three.s) == 1 && !strcmp(said(since, three.s), ""));
    taken = sent;
    arrive(three.s, raw, after(PORTAL_WRITER(raw), three, 50001));
    check("and the connection goes on: the same entry under a right sync runs", three.s->bumps == 2);
    taken = sent;

    pair four = bumped();
    arrive(four.s, raw, written(PORTAL_WRITER(raw), id_in(four.v, four.key), portal_bytes_of("sensor"), 0, 0, NULL));
    since = sent;
    portal_flush(&four.s->core);
    check("from sync 0 the host answers with where it stands, even when neither side has more to say",
          count_since(since, four.s) == 1 && seen_of(from_since(since, four.s)).which == 0 && seen_of(from_since(since, four.s)).count == 0);
    taken = sent;
  }
  {
    // Rule 5, for a visitor. The host has its entries 1 and 2, and the frame with 3 and 4, two calls, is lost. Then a frame
    // with a call of the host arrives, with one of these syncs.
    static const struct {
      uint32_t sync;
      bool valid;
      int waiting; // the entries of the visitor that are not acknowledged after it
    } cases[] = { { 0, false, 2 }, { 1, true, 2 }, { 3, true, 1 }, { 4, true, 0 }, { 5, false, 2 }, { 4294967295u, false, 2 } };
    bool ended = true, accepted = true;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
      pair p = bumped();
      const portal_connection *visits = place(p.v, p.key);
      portal_call(&p.v->core, p.key, "hang", PORTAL_NONE), portal_call(&p.v->core, p.key, "hang", PORTAL_NONE);
      portal_flush(&p.v->core);
      since = taken = sent;
      arrive(p.v, raw,
             written(PORTAL_WRITER(raw), portal_bytes_of("sensor"), id_in(p.v, p.key), cases[i].sync, 1,
                     (portal_bytes[]){ calling(PORTAL_WRITER(e1), 50002, "hang") }));
      bool right = getFromState(visits, count) == cases[i].waiting;
      if (cases[i].valid) accepted = accepted && right && !p.v->closes && p.v->calls == 1 && !count_since(since, p.v);
      else
        ended = ended && right && p.v->closes == 1 && p.v->closed == p.key && p.v->closed_with == PORTAL_GONE && !p.v->calls &&
                !strcmp(said(since, p.v), "gone") && !portal_call(&p.v->core, p.key, "bump", PORTAL_NONE);
      taken = sent;
    }
    check("a visitor gets sync 0, or a sync above its last index: the visit ends with gone, and nothing in the frame is acknowledged or accepted", ended);
    check("a visitor gets a sync from 1 to its last index: the visit goes on", accepted);

    // Before `@enter` has its reply, the visitor has sent only 1, although two calls wait behind it.
    ended = true;
    for (uint32_t sync = 0; sync < 5; sync++) {
      node *v = make("v"), *nobody = make("nobody");
      nobody->dead = true;
      join(v, 1, nobody, 1, 0);
      uint32_t key = portal_open(&v->core, "sensor", 1);
      portal_call(&v->core, key, "hang", PORTAL_NONE), portal_call(&v->core, key, "hang", PORTAL_NONE);
      portal_flush(&v->core);
      since = taken = sent;
      arrive(v, raw,
             written(PORTAL_WRITER(raw), portal_bytes_of("sensor"), id_in(v, key), sync, 1,
                     (portal_bytes[]){ replying(PORTAL_WRITER(e1), 50000, 1, PORTAL_OK, PORTAL_NONE) }));
      ended = ended && (sync == 1 ? v->entered == 1 && !v->closes
                                  : !v->entered && v->closes == 1 && v->closed_with == PORTAL_GONE && !strcmp(said(since, v), "gone"));
      taken = sent;
    }
    check("before @enter is replied to, a visit ends with gone at any sync but 1, whatever calls wait behind it", ended);

    // Rule 15 comes first: a sync that cannot be read.
    pair p = bumped();
    portal_writer x = PORTAL_WRITER(raw); // [0, "sensor", id, "x", []]
    portal_write(&x, PORTAL_LIST, 5);
    portal_write(&x, PORTAL_UINT, 0);
    portal_write_text(&x, "sensor");
    portal_write_bytes(&x, PORTAL_TEXT, id_in(p.v, p.key));
    portal_write_text(&x, "x");
    portal_write(&x, PORTAL_LIST, 0);
    since = sent;
    arrive(p.v, raw, x.length);
    check("a visitor gets a sync that cannot be read: the visit ends with failed, and not with gone",
          !strcmp(said(since, p.v), "failed") && p.v->closed_with == PORTAL_FAILED);
    taken = sent;
  }
  {
    // Rule 5, for a visitor that starts again with the id of its last visit. The host still holds that connection, with sync
    // 2. The second time, the visitor also makes two calls before the visit opens.
    static portal_api repeats;
    repeats = wired, repeats.random = sevens;
    bool ended = true, enters = true;
    for (int calls = 0; calls <= 2; calls += 2) {
      node *v = make("v"), *s = sensor(v, 50000, 100), *again = make("v");
      setInState(&v->core, api, &repeats), setInState(&again->core, api, &repeats);
      uint32_t key = portal_open(&v->core, "sensor", 1);
      portal_call(&v->core, key, "bump", PORTAL_NONE);
      run();
      v->dead = true;
      join(again, 1, s, 1, 0);
      since = sent;
      key = portal_open(&again->core, "sensor", 1);
      for (int i = 0; i < calls; i++) portal_call(&again->core, key, "bump", PORTAL_NONE);
      run();
      ended = ended && sent - since == 3 && again->closes == 1 && again->closed == key && again->closed_with == PORTAL_GONE && !again->entered &&
              s->closes == 1 && s->closed_with == PORTAL_GONE && !held_on(s, 1, false) && s->bumps == 1;
      key = portal_open(&again->core, "sensor", 1);
      a = portal_call(&again->core, key, "bump", PORTAL_NONE);
      run();
      enters = enters && again->entered == 1 && as_uint(body_of(again, key, a)) == 2;
    }
    check("a visitor enters with the id of a connection that the host still holds: three frames are sent, both sides end with gone", ended);
    check("after that, the visitor enters with the same id", enters);
  }
  {
    // Rule 4: an error in the reply to @enter means that the visitor is rejected.
    node *v = make("v"), *s = sensor(v, 50000, 300);
    since = sent;
    uint32_t key = portal_open(&v->core, "sensor", 1);
    portal_flush(&v->core);
    packet enter = *from_since(since, v);
    hand(); // the host begins the connection
    portal_flush(&s->core);
    taken = sent; // and its own reply is lost: an error arrives in its place
    since = sent;
    arrive(v, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of("sensor"), id_in(v, key), 1, 1,
                   (portal_bytes[]){ replying(PORTAL_WRITER(e1), 50000, 1, PORTAL_DENIED, portal_bytes_of("not now")) }));
    bool refused = v->closes == 1 && v->closed == key && v->closed_with == PORTAL_DENIED && v->entered == 0 && !strcmp(said(since, v), "denied");
    hand(); // the visitor's ended frame reaches the host
    since = sent;
    deliver(&enter); // the same first frame once more: it begins a connection again only if the host dropped the old one
    portal_flush(&s->core);
    check("an error in the reply to @enter: entering ends with it, and the ended frame carries it", refused);
    check("and the host drops the connection", entry_of(from_since(since, s), 0).index == 300);
    taken = sent;
  }
  {
    // Rule 4: a payload in the reply to @enter is not read.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    uint32_t key = portal_open(&v->core, "sensor", 1);
    portal_flush(&v->core);
    hand();
    portal_flush(&s->core);
    taken = sent;
    arrive(v, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of("sensor"), id_in(v, key), 1, 1,
                   (portal_bytes[]){ replying(PORTAL_WRITER(e1), 50000, 1, PORTAL_OK, pack_text(PORTAL_WRITER(room), portal_bytes_of("hello"))) }));
    int entered = v->entered;
    portal_call(&v->core, key, "bump", PORTAL_NONE);
    run();
    check("a payload in the reply to @enter is not read: entering opens, and a call runs", entered == 1 && s->bumps == 1);
  }
  {
    // Rule 3: a rejected visitor.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    s->shut = true;
    since = sent;
    portal_open(&v->core, "sensor", 1);
    portal_flush(&v->core);
    packet enter = *from_since(since, v);
    hand();
    bool answered = !strcmp(said(since, s), "denied");
    since = sent;
    deliver(&enter); // the same first frame once more
    check("not let in: the ended frame with denied, and entering ends with it",
          answered && v->closes == 1 && v->closed_with == PORTAL_DENIED && v->entered == 0);
    check("not let in: nothing is kept, so the same first frame is asked about again", !strcmp(said(since, s), "denied") && s->asked_in == 2);
    taken = sent;
  }
  {
    // Rule 3, and C's fixed table: no slot for one more visitor, until a visitor is quiet. The sleeper enters
    // first and sends nothing after that.
    node *full = make("room"), *crowd = make("crowd"), *more = make("more"), *sleeper = make("sleeper");
    join(crowd, 1, full, 1, 0);
    join(more, 1, full, 2, 0);
    join(sleeper, 1, full, 3, 0);
    portal_expose(&full->core, "room", "a room", PORTAL_NO_ACTIONS, NULL);
    uint32_t asleep = portal_open(&sleeper->core, "room", 1);
    run();
    uint32_t slept = full->opened;
    for (int i = 1; i < PORTAL_QUIET_TICKS; i++) portal_tick(&full->core); // one short of quiet
    for (int i = 1; i < PORTAL_MAX_CONNECTIONS; i++) portal_open(&crowd->core, "room", 1);
    run();
    uint32_t key = portal_open(&more->core, "room", 1);
    run();
    check("no room for one more visitor: the ended frame with failed",
          full->opens == PORTAL_MAX_CONNECTIONS && more->closes == 1 && more->closed == key && more->closed_with == PORTAL_FAILED);
    portal_tick(&full->core); // now the sleeper is quiet, and the crowd is not
    key = portal_open(&more->core, "room", 1);
    portal_flush(&more->core);
    hand(); // the new visitor's first frame, and the ended frame it causes
    bool ended = full->closes == 1 && full->closed == slept && full->closed_with == PORTAL_GONE && full->opens == PORTAL_MAX_CONNECTIONS &&
                 sleeper->closes == 1 && sleeper->closed == asleep && sleeper->closed_with == PORTAL_GONE;
    run();
    check("with every place taken, a quiet visitor gives its place to a new one: the ended frame with gone to it, one PORTAL_CLOSE "
          "for it, then PORTAL_OPEN for the new one",
          ended && full->opens == PORTAL_MAX_CONNECTIONS + 1 && (full->opened & 255) == (slept & 255) && more->entered == 1 && !crowd->closes);

    node *holder = make("holder"), *nobody = make("nobody");
    nobody->dead = true;
    join(nobody, 1, holder, 1, 0);
    portal_expose(&holder->core, "holder", "a holder", PORTAL_NO_ACTIONS, NULL);
    since = sent;
    arrive(holder, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of("0123456789abcdef0123456789abcdef0123"), portal_bytes_of("holder"), 0, 1,
                   (portal_bytes[]){ calling(PORTAL_WRITER(e1), 1, "@enter") }));
    portal_flush(&holder->core);
    check("an id longer than PORTAL_ID_SIZE is answered with failed, and one of 36 bytes is held where it fits",
          PORTAL_ID_SIZE >= 36 ? !strcmp(said(since, holder), "") && entry_of(from_since(since, holder), 0).reply == 1 : !strcmp(said(since, holder), "failed"));
    taken = sent;
  }
  {
    // Rules 2 and 7: until @enter gets its reply, the visitor's frame carries only @enter; a truncated queue.
    // The calls are @ping, which the core replies to itself, with unknown: a host accepts as many of those as
    // its queue has room for, whereas it accepts a call for the app only once its own entries are acknowledged.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    uint32_t key = portal_open(&v->core, "sensor", 1);
    for (int n = 0; n < 3; n++) portal_call(&v->core, key, "@ping", PORTAL_NONE); // made before @enter gets its reply
    since = sent;
    portal_flush(&v->core);
    seen alone = seen_of(from_since(since, v));
    entry only = entry_of(from_since(since, v), 0);
    check("until @enter is replied to, the visitor's frame carries it alone, with sync 0",
          count_since(since, v) == 1 && alone.which == 0 && alone.sync == 0 && alone.count == 1 && only.index == 1 && portal_is(only.name, "@enter"));
    hand();
    portal_flush(&s->core);
    hand();
    since = sent;
    portal_flush(&v->core);
    packet whole = *from_since(since, v);
    check("the calls that waited behind it follow",
          seen_of(&whole).count == 3 && entry_of(&whole, 0).index == 2 && entry_of(&whole, 1).index == 3 && entry_of(&whole, 2).index == 4);
    taken = sent;
    packet two = cut(&whole, 2); // the visitor's queue, truncated after two
    deliver(&two);
    since = sent;
    portal_flush(&s->core);
    check("a queue cut short is taken as far as it goes", seen_of(from_since(since, s)).sync == 3 && seen_of(from_since(since, s)).count == 2);
    hand();
    since = sent;
    portal_flush(&v->core);
    packet rest = *from_since(since, v);
    hand();
    since = sent;
    portal_flush(&s->core);
    check("the rest follows when the first are confirmed, and is taken",
          seen_of(&rest).count == 1 && entry_of(&rest, 0).index == 4 && seen_of(from_since(since, s)).sync == 4 &&
            entry_of(from_since(since, s), 0).reply == 4);
    run();
  }
  {
    // Rule 2: giving up before @enter gets its reply.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    uint32_t key = portal_open(&v->core, "sensor", 1);
    portal_flush(&v->core);
    since = sent;
    portal_close(&v->core, key);
    check("a visitor gives up before @enter is replied to: the ended frame with gone", !strcmp(said(since, v), "gone") && v->closes == 0);
    run();
    check("and the host, where it had not opened, is not told", s->opens == 0 && s->closes == 0);
  }
  {
    // Rule 10: the ended frame ends the connection, and nothing responds to it.
    pair one = bumped(), two = bumped();
    since = sent;
    arrive(one.s, raw, ending(PORTAL_WRITER(raw), id_in(one.v, one.key), portal_bytes_of("sensor"), 9, "busy"));
    arrive(two.s, raw, ending(PORTAL_WRITER(raw), id_in(two.v, two.key), portal_bytes_of("sensor"), UINT32_MAX, NULL));
    check("the ended frame ends the connection and nothing answers it, even when its code cannot be read",
          one.s->closes == 1 && one.s->closed_with == PORTAL_FAILED && two.s->closes == 1 && two.s->closed_with == PORTAL_FAILED &&
            count_since(since, one.s) + count_since(since, two.s) == 0);
    taken = sent;
  }
  {
    // Rule 10: while a call is decided, `allow` unexposes the name, and enters another one, which gets the slot that this
    // frees. The connection has ended with gone, so the call gets no reply, no action runs, and the app receives no event.
    static const char *const methods[] = { "@describe", "@ping", "bump", "secret" };
    node *nobody = make("nobody");
    nobody->dead = true;
    bool all_gone = true;
    for (int i = 0; i < 8; i++) {
      node *v = make("v"), *s = sensor(v, 50000, 0);
      bool acts = i % 2; // the name is exposed with actions, or with none
      if (acts) portal_unexpose(&s->core, "sensor"), portal_expose(&s->core, "sensor", "a gauge", PORTAL_ACTIONS(sensor_actions), NULL);
      pair p = bump(v, s);
      const portal_connection *slot = place(p.s, p.s->opened);
      int runs = acted.runs;
      join(p.s, 2, nobody, 1, 0);
      p.s->drops = methods[i / 2];
      since = sent;
      a = portal_call(&p.v->core, p.key, methods[i / 2], PORTAL_NONE);
      run();
      all_gone = all_gone && p.v->closes == 1 && p.v->closed_with == PORTAL_GONE && !reply_to(p.v, p.key, a) && acted.runs == runs &&
                 p.s->calls == !acts && !p.s->closes && !strcmp(said(since, p.s), "gone,") && // the ended frame, and the new visit's first one
                 getFromState(slot, handle) != p.s->opened && !getFromState(slot, hosted) && getFromState(slot, count) == 1;
    }
    check("allow unexposes the name while @describe, another reserved name, a call or a call that it refuses is decided: the "
          "visitor receives the ended frame with gone and nothing else",
          all_gone);
    acted.runs = 0; // these were bumps: part 7 counts what runs there
    node *v = make("v"), *s = sensor(v, 50000, 0);
    join(s, 2, nobody, 1, 0);
    s->drops = "@enter";
    since = sent;
    portal_open(&v->core, "sensor", 1);
    run();
    check("allow unexposes the name while @enter is decided: the ended frame with gone, and no connection begins",
          v->closes == 1 && v->closed_with == PORTAL_GONE && !v->entered && !strcmp(said(since, s), "gone,") && !held_on(s, 1, false));
  }
  {
    // Rule 11: a frame of a connection that the receiver does not know.
    node *s = make("sensor"), *nobody = make("nobody");
    nobody->dead = true;
    join(nobody, 1, s, 1, 0);
    portal_expose(&s->core, "sensor", "a gauge", PORTAL_NO_ACTIONS, NULL);
    size_t stray =
      written(PORTAL_WRITER(raw), portal_bytes_of("stranger"), portal_bytes_of("elsewhere"), 4, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 5, "read") });
    uint8_t beginning[128];
    size_t begins = written(PORTAL_WRITER(beginning), portal_bytes_of("stranger"), portal_bytes_of("elsewhere"), 0, 1,
                            (portal_bytes[]){ calling(PORTAL_WRITER(e1), 1, "@enter") });
    s->links[1].shared = true; // the ether lets through what is addressed to an id the core listens for
    since = sent;
    arrive(s, raw, stray), arrive(s, beginning, begins);
    check("on a shared medium it gets no answer, a beginning for a name not exposed here neither", count_since(since, s) == 0);
    s->links[1].shared = false;
    since = sent;
    arrive(s, raw, stray), arrive(s, beginning, begins);
    check("on a link of its own it is answered gone, and so is that beginning", !strcmp(said(since, s), "gone,gone"));
    s->links[1].shared = true;
    since = sent;
    arrive(s, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of("stranger"), portal_bytes_of("sensor"), 4, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 5, "read") }));
    check("addressed to a name exposed here, it is answered gone even on a shared medium", !strcmp(said(since, s), "gone"));
    taken = sent;
  }
  {
    // Rule 12, at the real top. The host has used every index below 4294967295: the reply to the visitor's
    // call gets that one, and the next reply would need a larger one. The visitor's sync is moved
    // forward with it, as if it had accepted all of those.
    pair p = bumped();
    setInState(place(p.s, p.s->opened), next, 4294967295u);
    setInState(place(p.v, p.key), sync, 4294967294u);
    a = portal_call(&p.v->core, p.key, "bump", PORTAL_NONE);
    run();
    bool fine = as_uint(body_of(p.v, p.key, a)) == 2 && getFromState(place(p.v, p.key), sync) == 4294967295u;
    since = sent;
    b = portal_call(&p.v->core, p.key, "bump", PORTAL_NONE);
    run(); // the second bump runs, and its reply would need 4294967296
    check("a host that would need an index above the top ends the connection with gone",
          fine && p.s->bumps == 3 && !strcmp(said(since, p.s), "gone") && p.v->closed_with == PORTAL_GONE && !reply_to(p.v, p.key, b));
    check("its app learns that from portal_reply, not from an event", p.s->refused == 1 && p.s->closes == 0);

    pair q = bumped();
    setInState(place(q.s, q.s->opened), next, 4294967295u);
    setInState(place(q.v, q.key), sync, 4294967294u);
    portal_call(&q.v->core, q.key, "bump", PORTAL_NONE);
    run();
    since = sent;
    portal_call(&q.v->core, q.key, "@describe", PORTAL_NONE);
    run();
    check("an answer of the core's own above the top ends the connection, and the host is told",
          !strcmp(said(since, q.s), "gone") && q.s->closes == 1 && q.s->closed_with == PORTAL_GONE && !strcmp(q.s->reason, "index limit reached"));

    pair r = bumped();
    setInState(place(r.v, r.key), next, 4294967295u);
    setInState(place(r.s, r.s->opened), sync, 4294967294u);
    a = portal_call(&r.v->core, r.key, "bump", PORTAL_NONE);
    run();
    since = sent;
    b = portal_call(&r.v->core, r.key, "bump", PORTAL_NONE);
    bool ended = !strcmp(said(since, r.v), "gone");
    run();
    check("a visitor that would need an index above the top ends the connection with gone",
          a == 4294967295u && replied(r.v, r.key, a, PORTAL_OK) && !b && ended && r.s->closed_with == PORTAL_GONE && r.v->closes == 0);
  }
  {
    // Rule 13: frames that are not one of the two kinds.
    pair p = bumped();
    portal_bytes vid = id_in(p.v, p.key);
    static const uint8_t answer[] = { 0x83, 0x02, 0x66, 's', 'e', 'n', 's', 'o', 'r', 0x00 }; // [2, "sensor", 0]
    static const uint8_t bare[] = { 0x00 };
    uint8_t one_end[64];
    portal_writer w = PORTAL_WRITER(one_end); // [0, from]
    portal_write(&w, PORTAL_LIST, 2);
    portal_write(&w, PORTAL_UINT, 0);
    portal_write_bytes(&w, PORTAL_TEXT, vid);
    since = sent;
    arrive(p.s, answer, sizeof answer), arrive(p.s, bare, sizeof bare), arrive(p.s, one_end, w.length);
    arrive(p.s, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of(""), portal_bytes_of("sensor"), 50001, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 3, "bump") }));
    arrive(p.s, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of("0123456789abcdef0123456789abcdef01234"), portal_bytes_of("sensor"), 50001, 1,
                   (portal_bytes[]){ calling(PORTAL_WRITER(e1), 3, "bump") }));
    check("frames that are not one of the two kinds are dropped: version 0's answer to a single call, one end only, an id of 0 or 37 bytes",
          count_since(since, p.s) == 0 && p.s->bumps == 1);
    arrive(p.s, raw, after(PORTAL_WRITER(raw), p, 50001));
    check("and the connection goes on: the same call in a right frame runs", p.s->bumps == 2);
    // An id is 1 to 36 characters, each a single byte from ! to ~. Bytes whose `from` or `to` is not a valid id are not
    // a frame: the packager produces no piece for them, in a connection frame or in the ended frame.
    static const char *const not_ids[] = { "", "0123456789abcdef0123456789abcdef01234", "two words", "tab\there", "del\x7f",
                                           "caf\xc3\xa9" };
    bool none = true;
    for (size_t i = 0; i < sizeof not_ids / sizeof *not_ids; i++)
      for (int side = 0; side < 2; side++) {
        portal_bytes from = portal_bytes_of(side ? "sensor" : not_ids[i]), to = portal_bytes_of(side ? not_ids[i] : "sensor");
        size_t length = written(PORTAL_WRITER(raw), from, to, 0, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 1, "@enter") });
        none = none && !head_of(p.s, raw, length).kind;
        length = ending(PORTAL_WRITER(raw), from, to, PORTAL_GONE, NULL);
        none = none && !head_of(p.s, raw, length).kind;
      }
    size_t edges = written(PORTAL_WRITER(raw), portal_bytes_of("!"), portal_bytes_of("~~~~~~" "~~~~~~" "~~~~~~" "~~~~~~" "~~~~~~" "~~~~~~"),
                           0, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 1, "@enter") });
    check("a from or a to that is empty, of 37 characters, or with a space, a control character, 0x7F or a byte above it, in a "
          "connection frame or the ended frame: the packager gives no piece; ids at the edges, ! and 36 of ~, are read",
          none && head_of(p.s, raw, edges).kind == PORTAL_PIECE_HEAD);
    run();
  }
  {
    // Rule 14: what a reader tolerates. Items after the listed ones, in a frame and in an entry.
    pair one = bumped();
    portal_writer w = PORTAL_WRITER(e2); // [3, "bump", <1>, "note"]
    portal_write(&w, PORTAL_LIST, 4);
    portal_write(&w, PORTAL_UINT, 3);
    portal_write_text(&w, "bump");
    portal_write_bytes(&w, PORTAL_BYTES, pack_uint(PORTAL_WRITER(e1), 1));
    portal_write_text(&w, "note");
    size_t length = written(PORTAL_WRITER(raw), id_in(one.v, one.key), portal_bytes_of("sensor"), 50001, 1, (portal_bytes[]){ portal_written(&w) });
    raw[0] = 0x86, raw[length++] = 0x63, raw[length++] = 'a', raw[length++] = 'b', raw[length++] = 'c'; // and "abc" after the entries
    arrive(one.s, raw, length);
    since = sent;
    portal_flush(&one.s->core);
    check("items after the named ones are ignored, in a frame and in an entry", one.s->bumps == 2 && entry_of(from_since(since, one.s), 0).reply == 3);
    taken = sent;

    // A code that the core does not know: in a reply, and in the ended frame.
    pair two = bumped();
    uint32_t asked = portal_call(&two.v->core, two.key, "bump", PORTAL_NONE);
    portal_flush(&two.v->core);
    taken = sent;
    arrive(two.v, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of("sensor"), id_in(two.v, two.key), asked, 1,
                   (portal_bytes[]){ replying(PORTAL_WRITER(e1), 50002, asked, 9, portal_bytes_of("later")) }));
    node *three = make("v"), *nobody = make("nobody");
    nobody->dead = true;
    join(three, 1, nobody, 1, 0);
    uint32_t entering = portal_open(&three->core, "sensor", 1);
    run();
    arrive(three, raw, ending(PORTAL_WRITER(raw), portal_bytes_of("sensor"), id_in(three, entering), 9, "later"));
    check("a code that it does not know is read as failed, in a reply and in the ended frame",
          replied(two.v, two.key, asked, PORTAL_FAILED) && three->closes == 1 && three->closed_with == PORTAL_FAILED);
    taken = sent;

    // Reserved names, which the core replies to itself, except @describe into a visit.
    pair four = bumped();
    int handed = four.s->calls;
    uint32_t ping = portal_call(&four.v->core, four.key, "@ping", PORTAL_NONE);
    uint32_t enter_again = portal_call(&four.v->core, four.key, "@enter", PORTAL_NONE);
    uint32_t describing = portal_call(&four.v->core, four.key, "@describe", PORTAL_NONE);
    run();
    check("a call to a reserved name that it does not know is replied to with unknown",
          replied(four.v, four.key, ping, PORTAL_UNKNOWN) && four.s->calls == handed);
    check("@enter anywhere but at the beginning is replied to with failed", replied(four.v, four.key, enter_again, PORTAL_FAILED));
    check("@describe is replied to with what the name was exposed with",
          replied(four.v, four.key, describing, PORTAL_OK) && same_bytes(body_of(four.v, four.key, describing), sensor_description));
    // The host calls @describe on its visitor twice: first the visitor's app replies with what it provides, then it
    // provides nothing, and fails the call with unknown as it fails every call it does not know.
    uint8_t provided[48];
    portal_bytes visiting = described(PORTAL_WRITER(provided), NULL, "a visitor");
    four.v->provides = visiting;
    uint32_t asked_about = portal_call(&four.s->core, four.s->opened, "@describe", PORTAL_NONE);
    run();
    four.v->provides = PORTAL_NONE;
    int told = four.v->calls;
    uint32_t asked_again = portal_call(&four.s->core, four.s->opened, "@describe", PORTAL_NONE);
    run();
    check("a host calls @describe on its visitor: the visitor's app receives it as PORTAL_CALL and replies with what it "
          "provides, and the host receives that reply",
          asked_about && replied(four.s, four.s->opened, asked_about, PORTAL_OK) &&
            same_bytes(body_of(four.s, four.s->opened, asked_about), visiting));
    check("a visitor's app that fails @describe with unknown: the host receives unknown",
          asked_again && replied(four.s, four.s->opened, asked_again, PORTAL_UNKNOWN) && four.v->calls == told + 1);
    // A host in C calls no other reserved name on its visitor (portal_call returns 0), so the host's call is written
    // by hand, and the visitor's frame back carries the reply.
    uint8_t frame_in[128], call_in[32];
    uint32_t reserved_at = getFromState(place(four.s, four.s->opened), next);
    size_t in_length = written(PORTAL_WRITER(frame_in), portal_bytes_of("sensor"), id_in(four.v, four.key),
                               getFromState(place(four.v, four.key), next) - 1, 1, (portal_bytes[]){ calling(PORTAL_WRITER(call_in), reserved_at, "@ping") });
    since = sent, told = four.v->calls;
    arrive(four.v, frame_in, in_length);
    portal_flush(&four.v->core);
    entry back = entry_of(from_since(since, four.v), 0);
    check("a visitor's core replies to another reserved name itself, with unknown, and its app receives no PORTAL_CALL",
          back.reply == reserved_at && back.code == PORTAL_UNKNOWN && four.v->calls == told);
    taken = sent; // the reply to a call that its host never made goes no further
  }
  {
    // Rule 15: what a reader cannot read, in a connection it knows.
    pair one = bumped();
    portal_writer w = PORTAL_WRITER(e2); // [4]
    portal_write(&w, PORTAL_LIST, 1);
    portal_write(&w, PORTAL_UINT, 4);
    since = sent;
    arrive(one.s, raw,
           written(PORTAL_WRITER(raw), id_in(one.v, one.key), portal_bytes_of("sensor"), 50001, 3,
                   (portal_bytes[]){ calling(PORTAL_WRITER(e1), 3, "bump"), portal_written(&w), calling(PORTAL_WRITER(e3), 5, "bump") }));
    portal_flush(&one.s->core);
    check("a next entry that cannot be read ends the connection with failed",
          !strcmp(said(since, one.s), "failed") && one.s->closes == 1 && one.s->closed_with == PORTAL_FAILED);
    check("and sync does not move past it: the entry before it ran, the one after it did not", one.s->bumps == 2);
    taken = sent;

    pair two = bumped();
    portal_writer y = PORTAL_WRITER(e3); // [1, 1, 0, "x"]: a payload must be a byte string, so the rest of it cannot be read
    portal_write(&y, PORTAL_LIST, 4);
    portal_write(&y, PORTAL_UINT, 1);
    portal_write(&y, PORTAL_UINT, 1);
    portal_write(&y, PORTAL_UINT, 0);
    portal_write_text(&y, "x");
    since = sent;
    arrive(two.s, raw,
           written(PORTAL_WRITER(raw), id_in(two.v, two.key), portal_bytes_of("sensor"), 50001, 3,
                   (portal_bytes[]){ portal_written(&y), replying(PORTAL_WRITER(e1), 2, 0, 99, portal_bytes_of("x")), calling(PORTAL_WRITER(e2), 3, "bump") }));
    check("a repeat is skipped by its index alone, even when the rest of it cannot be read", two.s->bumps == 2 && count_since(since, two.s) == 0);
    portal_writer x = PORTAL_WRITER(raw); // [0, from, "sensor", "x", []]
    portal_write(&x, PORTAL_LIST, 5);
    portal_write(&x, PORTAL_UINT, 0);
    portal_write_bytes(&x, PORTAL_TEXT, id_in(two.v, two.key));
    portal_write_text(&x, "sensor");
    portal_write_text(&x, "x");
    portal_write(&x, PORTAL_LIST, 0);
    arrive(two.s, raw, x.length);
    check("a sync that cannot be read ends the connection with failed", !strcmp(said(since, two.s), "failed") && two.s->closed_with == PORTAL_FAILED);
    taken = sent;

    pair three = bumped();
    portal_writer z = PORTAL_WRITER(e1); // ["x", "bump"]: no index to skip it by
    portal_write(&z, PORTAL_LIST, 2);
    portal_write_text(&z, "x");
    portal_write_text(&z, "bump");
    since = sent;
    arrive(three.s, raw,
           written(PORTAL_WRITER(raw), id_in(three.v, three.key), portal_bytes_of("sensor"), 50001, 2,
                   (portal_bytes[]){ portal_written(&z), calling(PORTAL_WRITER(e2), 3, "bump") }));
    check("an entry whose index cannot be read ends the connection with failed, wherever it stands",
          !strcmp(said(since, three.s), "failed") && three.s->bumps == 1 && three.s->closed_with == PORTAL_FAILED);
    taken = sent;
  }
  {
    // Rule 17: two calls for the app in one frame, each getting a reply as large as a frame holds. The host
    // accepts the second once the reply to the first is acknowledged, so each reply finds room.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    uint32_t key = portal_open(&v->core, "sensor", 1);
    run();
    a = portal_call(&v->core, key, "fill", PORTAL_NONE);
    b = portal_call(&v->core, key, "fill", PORTAL_NONE);
    portal_flush(&v->core);
    hand(); // the two calls, in one frame
    since = sent;
    portal_flush(&s->core);
    bool waits = s->calls == 1 && seen_of(from_since(since, s)).sync == a;
    hand(); // the first reply
    portal_flush(&v->core);
    hand(); // which the visitor acknowledges, resending the second call
    bool then = s->calls == 2;
    run();
    check("two calls for the app in one frame: the second is taken once the answer to the first is confirmed, and neither is "
          "answered failed",
          waits && then && replied(v, key, a, PORTAL_OK) && replied(v, key, b, PORTAL_OK) && s->calls == 2);

    // Two calls that cross: the visitor's and the host's are sent at the same time. The visitor accepts the host's
    // call while its own is waiting, and the host accepts the visitor's once its own is acknowledged.
    a = portal_call(&v->core, key, "bump", PORTAL_NONE);
    b = portal_call(&s->core, s->opened, "name", PORTAL_NONE);
    portal_flush(&v->core), portal_flush(&s->core);
    hand();
    bool crossed = s->bumps == 0 && v->calls == 1;
    run();
    check("two calls that cross both end: the visitor takes the host's call while its own waits",
          crossed && as_uint(body_of(v, key, a)) == 1 && says(s, s->opened, b, "v") && s->bumps == 1);
    check("a host calls no reserved name other than @describe on its visitor: portal_call returns 0 for @ping and for @enter",
          !portal_call(&s->core, s->opened, "@ping", PORTAL_NONE) && !portal_call(&s->core, s->opened, "@enter", PORTAL_NONE));
    check("portal_call returns 0 for an empty action name, for a visitor and for a host, and queues nothing",
          !portal_call(&v->core, key, "", PORTAL_NONE) && !portal_call(&s->core, s->opened, "", PORTAL_NONE) &&
            !getFromState(place(v, key), count) && !getFromState(place(s, s->opened), count));
  }
  {
    // Rule 18, and the core's only clock: unacknowledged entries are resent at each portal_tick, also after
    // PORTAL_QUIET_TICKS of them with nothing from the visitor, and again once it is heard from. The frame with which the
    // visitor is heard from, a duplicate, makes the host send nothing.
    pair p = bumped();
    a = portal_call(&p.v->core, p.key, "bump", PORTAL_NONE);
    portal_flush(&p.v->core);
    p.v->dead = true; // the reply goes nowhere
    run();
    since = sent;
    for (int i = 0; i < PORTAL_QUIET_TICKS + 3; i++) portal_tick(&p.s->core), run();
    size_t again = count_since(since, p.s);
    p.v->dead = false;
    since = sent;
    portal_tick(&p.v->core);
    run();
    bool waits = !count_since(since, p.s) && !reply_to(p.v, p.key, a);
    portal_tick(&p.s->core);
    run();
    check("an answer that is not confirmed is said again at every portal_tick, also to a quiet visitor (rule 18)",
          again == PORTAL_QUIET_TICKS + 3 && waits && replied(p.v, p.key, a, PORTAL_OK) && p.s->bumps == 2);
  }
  {
    // Rule 18: one frame of an exchange is lost, of each kind. The exchange is complete after a portal_tick on both sides:
    // the call ran once, the visitor received one reply, and no entry waits to be acknowledged.
    static const struct {
      const char *name;
      bool (*loses)(const packet *);
    } losses[] = { { "the frame with a call is lost: the exchange is complete after a portal_tick", with_call },
                   { "the frame with a reply is lost: the exchange is complete after a portal_tick", with_reply },
                   { "the frame with only a sync is lost: the exchange is complete after a portal_tick", with_sync } };
    for (size_t i = 0; i < sizeof losses / sizeof *losses; i++) {
      pair p = bumped();
      const portal_connection *visits = place(p.v, p.key), *hosts = place(p.s, p.s->opened);
      int replies = p.v->reply_count;
      lose = losses[i].loses;
      a = portal_call(&p.v->core, p.key, "bump", PORTAL_NONE);
      run();
      bool incomplete = !lose && (getFromState(visits, count) || getFromState(hosts, count));
      portal_tick(&p.v->core), portal_tick(&p.s->core);
      run();
      check(losses[i].name, incomplete && p.s->bumps == 2 && replied(p.v, p.key, a, PORTAL_OK) && p.v->reply_count == replies + 1 &&
                              !getFromState(visits, count) && !getFromState(hosts, count));
    }
  }
  {
    // Calls made back to back: each is made when the reply to the one before it has arrived, while the frame that
    // acknowledges that reply is still on the wire. Three frames are sent for each call: the call, its reply, and the frame
    // that acknowledges the reply.
    pair p = bumped();
    int made = 0;
    for (frames = 0; made < 3000 && frames <= 3 * 3000; made++) {
      a = portal_call(&p.v->core, p.key, "bump", PORTAL_NONE);
      portal_flush(&p.v->core);
      while (taken < sent && frames <= 3 * 3000 && !reply_to(p.v, p.key, a)) {
        pass(&wire[taken++ % 128]);
        portal_flush(&p.v->core), portal_flush(&p.s->core);
      }
    }
    run();
    check("3,000 calls made back to back: three frames are sent for each", made == 3000 && frames == 3 * 3000 && p.s->bumps == 3001);
    printf("      (%d calls, %zu frames)\n", made, frames);
  }
  {
    // Rule 19, for a visitor. It has entered, and one of its calls has no reply yet. Then another sender, who knows both
    // ids, sends it a call, a reply to its call, a sync above its last index, and the ended frame. After that, the host sends
    // the first and the last of these. 0 is a sender that the ether does not identify.
    static const struct {
      uint32_t host, other;
    } senders[] = { { 5, 6 }, { 5, 0 }, { 0, 6 } };
    portal_bytes name = portal_bytes_of("sensor");
    bool dropped = true, accepted = true, reported = true;
    for (size_t i = 0; i < sizeof senders / sizeof *senders; i++) {
      uint32_t who = senders[i].host, other = senders[i].other;
      node *v = make("v"), *s = sensor(v, 50000, 0);
      s->links[1].who = who;
      uint32_t key = portal_open(&v->core, "sensor", 1);
      a = portal_call(&v->core, key, "hang", PORTAL_NONE);
      run();
      bool opened = v->entered == 1 && v->who == who;
      uint8_t before[sizeof(portal_connection)], both[128], beyond[64], ended[64];
      portal_bytes id = id_in(v, key);
      size_t length = written(PORTAL_WRITER(both), name, id, a, 2,
                              (portal_bytes[]){ calling(PORTAL_WRITER(e1), 50001, "hang"), replying(PORTAL_WRITER(e2), 50002, a, PORTAL_OK, PORTAL_NONE) });
      size_t over = ending(PORTAL_WRITER(ended), name, id, PORTAL_GONE, "left");
      memcpy(before, place(v, key), sizeof before);
      inject(NULL, v, 1, other, both, length);
      inject(NULL, v, 1, other, beyond, written(PORTAL_WRITER(beyond), name, id, a + 1, 0, NULL));
      inject(NULL, v, 1, other, ended, over);
      since = sent;
      hand();
      portal_flush(&v->core);
      dropped = dropped && !v->calls && !reply_to(v, key, a) && !v->closes && !memcmp(before, place(v, key), sizeof before) && !count_since(since, v);
      inject(NULL, v, 1, who, both, length);
      hand();
      accepted = accepted && v->calls == 1 && replied(v, key, a, PORTAL_OK);
      opened = opened && v->who == who;
      inject(NULL, v, 1, who, ended, over);
      hand();
      accepted = accepted && v->closes == 1 && v->closed_with == PORTAL_GONE;
      reported = reported && opened && v->who == who;
    }
    check("another sender with the right ids cannot call a visitor, reply to its call, or end its visit: its frames change nothing and get no "
          "response",
          dropped);
    check("the same frames from the host itself are accepted: the visit goes on", accepted);
    check("the events of a visit report the sender of the reply to @enter", reported);

    // The limit of the rule: until it has the reply to `@enter`, a visitor accepts one from any sender.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    s->links[1].who = 5;
    uint32_t key = portal_open(&v->core, "sensor", 1);
    portal_flush(&v->core);
    hand();
    inject(NULL, v, 1, 6, raw,
           written(PORTAL_WRITER(raw), name, id_in(v, key), 1, 1, (portal_bytes[]){ replying(PORTAL_WRITER(e1), 700, 1, PORTAL_OK, PORTAL_NONE) }));
    hand();
    bool entered = v->entered == 1 && v->who == 6;
    run(); // the frames of the host, which are dropped then
    check("until it has the reply to @enter, a visitor accepts one from any sender, and then drops the frames of the host",
          entered && !v->closes && getFromState(place(v, key), sync) == 700);
  }
  {
    // Rule 20: a frame of another version, for a connection that the core does not know. The core exposes "sensor", and its
    // own visit into "elsewhere" is entering.
    static const uint32_t numbers[] = { 1, 2, 4, 24, 4294967295u };
    static const uint8_t single[] = { 0x83, 0x01, 0x66, 's', 'e', 'n', 's', 'o', 'r', 0x64, 'b', 'u', 'm', 'p' }; // [1, "sensor", "bump"]
    static const uint8_t no_from[] = { 0x83, 0x04, 0x60, 0x66, 's', 'e', 'n', 's', 'o', 'r' };                    // [4, "", "sensor"]
    static const uint8_t no_to[] = { 0x82, 0x04, 0x62, 'a', '1' };                                                // [4, "a1"]
    static uint8_t before[sizeof(portal_connection) * PORTAL_MAX_CONNECTIONS];
    node *s = make("sensor"), *nobody = make("nobody");
    nobody->dead = true;
    join(nobody, 1, s, 1, 0);
    portal_expose(&s->core, "sensor", "a gauge", PORTAL_NO_ACTIONS, NULL);
    uint32_t inside = portal_open(&s->core, "elsewhere", 1);
    portal_bytes stranger = portal_bytes_of("stranger");
    memcpy(before, getFromState(&s->core, connections), sizeof before);
    bool rejected = true, silent = true;
    for (size_t i = 0; i < sizeof numbers / sizeof *numbers; i++) {
      since = sent;
      arrive(s, raw, another(PORTAL_WRITER(raw), numbers[i], stranger, portal_bytes_of("sensor")));
      seen over = seen_of(from_since(since, s));
      rejected = rejected && !strcmp(said(since, s), "failed") && portal_is(over.from, "sensor") && portal_is(over.to, "stranger");
    }
    bool nothing_called = !s->asked_in && !s->opens && !s->closes && !s->calls && !memcmp(before, getFromState(&s->core, connections), sizeof before);
    check("a frame of another version, addressed to a name exposed here: the ended frame with failed. No connection begins, and neither "
          "`allow` nor the app is called",
          rejected && nothing_called);
    for (int shared = 0; shared < 2; shared++) { // on a shared medium, the ether lets through only the frame for the id of the visit
      s->links[1].shared = shared;
      since = sent;
      arrive(s, single, sizeof single); // version 0's single call, which is read as a frame from "sensor" to "bump"
      arrive(s, raw, another(PORTAL_WRITER(raw), 4, stranger, portal_bytes_of("elsewhere")));
      arrive(s, raw, another(PORTAL_WRITER(raw), 4, stranger, id_in(s, inside)));
      silent = silent && !count_since(since, s);
    }
    check("a frame of another version, addressed to any other id, gets no response, on a dedicated link and on a shared medium",
          silent && !s->closes && !memcmp(before, getFromState(&s->core, connections), sizeof before));
    s->links[1].shared = false;
    since = sent;
    arrive(s, no_from, sizeof no_from), arrive(s, no_to, sizeof no_to);
    check("a list that starts with 4, with an empty from or no to, is not a frame of another version: no response",
          !count_since(since, s) && !memcmp(before, getFromState(&s->core, connections), sizeof before));

    node *v = make("v");
    join(v, 1, nobody, 1, 0);
    uint32_t key = portal_open(&v->core, "sensor", 1);
    portal_flush(&v->core);
    since = sent;
    arrive(v, raw, another(PORTAL_WRITER(raw), 4, portal_bytes_of("sensor"), id_in(v, key)));
    check("a visitor that is entering gets a frame of another version from the host: the visit ends with failed, and the ended frame is sent",
          !strcmp(said(since, v), "failed") && v->closes == 1 && v->closed == key && v->closed_with == PORTAL_FAILED && !v->entered &&
            !held_on(v, 1, false) && !v->hearing);
    taken = sent;
  }
  {
    // Rule 20, for an open connection. The host gets the frame, and in the second round the visitor: first from another sender,
    // and then from the one that it remembers. The ether reports the visitor as 5 and the host as 6.
    portal_bytes name = portal_bytes_of("sensor");
    uint8_t before[sizeof(portal_connection)], frame[64];
    bool dropped = true, ended = true;
    for (int round = 0; round < 2; round++) {
      node *v = make("v"), *s = sensor(v, 50000, 0), *to = round ? v : s;
      v->links[1].who = 5, s->links[1].who = 6;
      uint32_t key = portal_open(&v->core, "sensor", 1);
      portal_call(&v->core, key, "bump", PORTAL_NONE);
      run();
      const portal_connection *held = place(to, round ? key : s->opened);
      size_t length = another(PORTAL_WRITER(frame), 4, round ? name : id_in(v, key), round ? id_in(v, key) : name);
      memcpy(before, held, sizeof before);
      since = sent;
      inject(NULL, to, 1, 7, frame, length);
      hand();
      dropped = dropped && !count_since(since, to) && !memcmp(before, held, sizeof before);
      a = portal_call(&v->core, key, "bump", PORTAL_NONE);
      run();
      dropped = dropped && as_uint(body_of(v, key, a)) == 2 && !v->closes && !s->closes;
      since = sent;
      inject(NULL, to, 1, round ? 6 : 5, frame, length);
      run(); // the ended frame reaches the other side, too
      ended = ended && !strcmp(said(since, to), "failed") && v->closes == 1 && v->closed == key && v->closed_with == PORTAL_FAILED &&
              s->closes == 1 && s->closed == s->opened && s->closed_with == PORTAL_FAILED && !held_on(v, 1, false) && !held_on(s, 1, false);
    }
    check("a frame of another version from another sender is dropped: the connection stays open, and the next call runs", dropped);
    check("a frame of another version from the sender that a host or a visitor remembers: the connection ends with failed, and the ended "
          "frame is sent",
          ended);

    // Over HTTP, each request is a separate link, and the response to it is the only frame that can be sent.
    pair p = bumped();
    node *nobody = make("nobody");
    nobody->dead = true;
    join(nobody, 1, p.s, 2, 0);
    since = sent;
    inject(NULL, p.s, 2, 0, frame, another(PORTAL_WRITER(frame), 4, id_in(p.v, p.key), name));
    hand();
    check("the host sends that ended frame on the link on which the frame of another version arrived",
          count_since(since, p.s) == 1 && from_since(since, p.s)->to == nobody && seen_of(from_since(since, p.s)).code == PORTAL_FAILED);

    // A visitor and a host that each read the other's frames as those of another version: on the wire, 0 becomes 4, and 3
    // becomes 7.
    node *v = make("v"), *s = sensor(v, 50000, 0);
    portal_open(&v->core, "sensor", 1);
    since = taken = sent;
    for (portal_flush(&v->core); taken < sent && sent - since < 20; portal_flush(&v->core), portal_flush(&s->core)) {
      packet k = wire[taken++ % 128];
      k.bytes[1] ^= 4;
      deliver(&k);
    }
    check("a visitor enters a host of another version: it is rejected with failed, and after four frames neither side responds",
          sent - since == 4 && v->closes == 1 && v->closed_with == PORTAL_FAILED && !v->entered && !s->asked_in && !s->opens && !s->closes &&
            !held_on(s, 1, false));
  }
  {
    // Nothing is kept between two pieces of a frame. The app ends a connection while its frame is
    // being read: the next entry names a connection that is gone, and is neither accepted nor replied to.
    pair p = bumped();
    since = sent;
    arrive(p.s, raw,
           written(PORTAL_WRITER(raw), id_in(p.v, p.key), portal_bytes_of("sensor"), 50001, 2,
                   (portal_bytes[]){ calling(PORTAL_WRITER(e1), 3, "quit"), calling(PORTAL_WRITER(e2), 4, "bump") }));
    check("an app that leaves while the frame is read: the rest of the frame is not read, and only the leaving is said",
          !strcmp(said(since, p.s), "gone") && p.s->bumps == 1);
    taken = sent;
  }

  // ── 4. The fixed limits ──
  printf("4. the fixed limits\n");
  uint8_t big[40];
  memset(big, 0x61, sizeof big);
  big[0] = 0x58, big[1] = 38; // a byte string of 38 bytes, as a value
  uint32_t oldest = 0, last = 0, queued = 0;
  longest = frames = 0;
  while ((a = portal_call(&eve->core, second, "echo", (portal_bytes){ big, sizeof big }))) {
    oldest = oldest ? oldest : a;
    last = a, queued++;
  }
  check("a queue that is full takes no more calls", queued >= PORTAL_QUEUE_SIZE / 53 && queued <= PORTAL_QUEUE_SIZE / 51);
  run();
  bool all = true;
  for (a = oldest; a <= last; a++) all = all && replied(eve, second, a, PORTAL_OK) && body_of(eve, second, a).length == sizeof big;
  check("every queued call was answered, in as many frames as it took", all && frames > 2);
  check("no frame was larger than the limit", longest <= PORTAL_FRAME_SIZE);
  printf("      (%u calls of %zu bytes went out, the longest frame was %zu bytes)\n", (unsigned)queued, sizeof big, longest);
  a = portal_call(&eve->core, second, "price", PORTAL_NONE);
  run();
  check("the queue takes calls again once it was confirmed", a && as_uint(body_of(eve, second, a)) == 5);

  node *door = make("door"), *last_in = make("late");
  join(last_in, 1, door, 1, 3);
  portal_expose(&door->core, "door", "a door", PORTAL_NO_ACTIONS, NULL);
  static const char *const knocks[] = { "knock0", "knock1", "knock2", "knock3", "knock4", "knock5", "knock6", "knock7" };
  for (int i = 0; i < PORTAL_MAX_CONNECTIONS + 2; i++) // first frames from visitors that never come back
    arrive(door, raw,
           written(PORTAL_WRITER(raw), portal_bytes_of(knocks[i % 8]), portal_bytes_of("door"), 0, 1, (portal_bytes[]){ calling(PORTAL_WRITER(e1), 1, "@enter") }));
  a = portal_open(&last_in->core, "door", 1);
  portal_flush(&last_in->core);
  hand(); // the new visitor's first frame arrives while no slot is free
  b = portal_call(&last_in->core, a, "price", PORTAL_NONE);
  run();
  check("visitors that never came back do not keep a new one out", as_uint(body_of(last_in, a, b)) == 5);

  // Descriptions that make answers of three sizes. One fits in a frame, but only a few of them fit in the queue. One
  // is larger than the queue, and one fits in the queue but in no frame: those two never fit.
  enum { WIDE = PORTAL_FRAME_SIZE - 60 < 96 ? PORTAL_FRAME_SIZE - 60 : 96, ASKED = PORTAL_QUEUE_SIZE / WIDE + 3 };
  static char wide[WIDE], huge[PORTAL_QUEUE_SIZE + 40], tall[PORTAL_QUEUE_SIZE - 16];
  answering(wide, sizeof wide), answering(huge, sizeof huge), answering(tall, sizeof tall);
  portal_expose(&door->core, "wide", wide, PORTAL_NO_ACTIONS, NULL);
  portal_close(&last_in->core, a);
  run();
  a = portal_open(&last_in->core, "wide", 1);
  for (oldest = last = 0, b = 0; b < ASKED; b++) {
    last = portal_call(&last_in->core, a, "@describe", PORTAL_NONE);
    oldest = oldest ? oldest : last;
  }
  frames = 0;
  run();
  for (all = true, b = oldest; b <= last; b++) all = all && replied(last_in, a, b, PORTAL_OK) && body_of(last_in, a, b).length == WIDE;
  check("answers of the core that have no room yet are given later, each once", all && last == oldest + ASKED - 1 && frames > 4);
  printf("      (%d describes of %d bytes each, into a queue of %d)\n", ASKED, WIDE, PORTAL_QUEUE_SIZE);
  const char *const never[] = { huge, tall };
  all = true;
  for (int i = 0; i < 2; i++) {
    portal_unexpose(&door->core, "wide");
    portal_expose(&door->core, "wide", never[i], PORTAL_NO_ACTIONS, NULL);
    run(); // the visit has ended
    a = portal_open(&last_in->core, "wide", 1);
    b = portal_call(&last_in->core, a, "@describe", PORTAL_NONE);
    run();
    all = all && replied(last_in, a, b, PORTAL_FAILED);
  }
  check("an answer that can never fit is failed: larger than the queue, or than any frame", all);

  // Every frame of this run again, truncated at each length and with each bit of its start flipped.
  // The sanitizers stop the run if the core reads or writes outside the memory it was given.
  size_t kinds = sent < 128 ? sent : 128, shots = 0;
  memcpy(corpus, wire, sizeof corpus);
  muted = true;
  for (size_t i = 0; i < kinds; i++) {
    packet k = corpus[i];
    for (size_t length = 0; length <= corpus[i].length; length++, shots++) {
      k.length = length;
      deliver(&k);
    }
    k.length = corpus[i].length;
    for (size_t bit = 0; bit < 8 * (k.length < 40 ? k.length : 40); bit++, shots++) {
      k.bytes[bit / 8] ^= (uint8_t)(1 << bit % 8);
      deliver(&k);
      k.bytes[bit / 8] ^= (uint8_t)(1 << bit % 8);
    }
  }
  muted = false;
  check("damaged and shortened frames were all survived", true);
  printf("      (%zu frames, %zu damaged copies)\n", kinds, shots);

  // Names that are not valid ids, on their own node: an empty one, one of 37 characters, and ones with a space, a control
  // character, 0x7F and a byte above it.
  node *odd = make("odd");
  const char *const not_ids[] = { "", "0123456789abcdef0123456789abcdef01234", "two words", "tab\there", "del\x7f", "caf\xc3\xa9" };
  int taken_up = 0, unheard_before = unheard;
  since = sent;
  for (size_t i = 0; i < sizeof not_ids / sizeof *not_ids; i++) {
    taken_up += portal_expose(&odd->core, not_ids[i], "odd", PORTAL_NO_ACTIONS, NULL);
    taken_up += portal_open(&odd->core, not_ids[i], 1) != 0;
  }
  portal_flush(&odd->core);
  check("a name that is not an id is neither exposed nor entered: empty, of 37 characters, or with a space, a control "
        "character, 0x7F or a byte above it",
        !taken_up && count_since(since, odd) == 0 && !odd->hearing && unheard == unheard_before);
  bool edges = portal_expose(&odd->core, "!~", "odd", PORTAL_NO_ACTIONS, NULL);
  portal_unexpose(&odd->core, "!~");
  check("and a name of the edge characters, ! and ~, is exposed", edges && !odd->hearing);

  // ── 5. A long random run ──
  // Two cores call each other at random through one connection, while two frames in ten are
  // lost, one in ten arrives twice, and frames land in any order. Each call carries the next number.
  printf("5. a long random run\n");
  node *p = make("p"), *q = make("q");
  setInState(&p->core, api, &airborne);
  setInState(&q->core, api, &airborne);
  join(p, 1, q, 1, 5);
  portal_expose(&q->core, "q", "a q", PORTAL_NO_ACTIONS, NULL);
  p->opened = portal_open(&p->core, "q", 1);
  portal_flush(&p->core);
  while (in_air) { // entering, with nothing lost
    flying k = air[0];
    memmove(air, air + 1, --in_air * sizeof *air);
    land(&k);
    portal_flush(&p->core), portal_flush(&q->core);
  }
  for (int step = 0; step < 300000; step++) {
    uint32_t dice = random32();
    node *n = dice & 1 ? p : q;
    if ((dice >> 1) % 4 && portal_call(&n->core, n->opened, "count", pack_uint(PORTAL_WRITER(room), n->sent + 1))) n->sent++;
    settle(p), settle(q);
    if ((dice >> 4) % 16 == 0) portal_tick(&n->core);
    portal_flush(&p->core), portal_flush(&q->core);
    for (dice >>= 8; in_air && dice % 3; dice = random32()) {
      size_t pick = random32() % in_air;
      uint32_t fate = random32() % 10;
      flying k = air[pick];
      if (fate == 0) doubled++; // it stays in the air, and arrives again later
      else air[pick] = air[--in_air];
      if (fate == 1 || fate == 2) lost++;
      else land(&k);
    }
  }
  int rounds = 0;
  for (int calm = 0; calm < 3 && rounds < 10000; rounds++) { // now nothing is lost: let it all finish
    settle(p), settle(q);
    portal_tick(&p->core), portal_tick(&q->core);
    portal_flush(&p->core), portal_flush(&q->core);
    calm = in_air || p->owed_from != p->owed_to || q->owed_from != q->owed_to ? 0 : calm + 1;
    while (in_air) {
      flying k = air[0];
      memmove(air, air + 1, --in_air * sizeof *air);
      land(&k);
    }
  }
  check("nothing went wrong on the way: no close, no call or reply out of turn", !p->bad && !q->bad && rounds < 10000);
  check("every call ran once, in order", q->ran == p->sent && p->ran == q->sent && p->sent > 1000 && q->sent > 1000);
  check("every call was answered once, in order", p->got == p->sent && q->got == q->sent);
  printf("      (%u and %u calls, %zu frames landed, %zu lost, %zu landed twice)\n", (unsigned)p->sent, (unsigned)q->sent, flown, lost, doubled);

  // ── 6. The scope ──
  // A table made the way an app makes one: a copy of the node's table, with one member set.
  printf("6. the scope\n");
  static portal_api limited;
  limited = wired, limited.push = patient, under = &wired;
  node *keen = make("keen"), *till = make("till");
  setInState(&keen->core, api, &limited);
  join(keen, 1, till, 1, 0);
  portal_expose(&till->core, "till", "a till", PORTAL_NO_ACTIONS, NULL);
  uint32_t key = portal_open(&keen->core, "till", 1); // `@enter` is waiting: one entry
  a = portal_call(&keen->core, key, "price", PORTAL_NONE);
  b = portal_call(&keen->core, key, "price", PORTAL_NONE);
  c = portal_call(&keen->core, key, "price", PORTAL_NONE); // three are waiting: refused
  int asked = pushes;
  run();
  d = portal_call(&keen->core, key, "price", PORTAL_NONE);
  run();
  check("a feature that replaces push is what the core's own operations call: a call over its limit is refused, and the push it "
        "replaced does the rest",
        asked == 4 && key && a && b && !c && d && as_uint(body_of(keen, key, a)) == 5 && as_uint(body_of(keen, key, b)) == 5 &&
          as_uint(body_of(keen, key, d)) == 5);

  bool right = true;
  for (size_t i = 0; i < nodes; i++) right = right && listens_right(&pool[i]);
  check("every core listens for the names it exposes and its own visits that are open, nothing else; no id was listened for "
        "twice, let go unheard, or sent from unheard",
        right && !unheard);

  portal_api missing = wired, closed = wired, anyone = wired;
  missing.etherUnlisten = NULL, closed.allow = NULL, anyone.allow = portal_anyone;
  check("a table with a member left out is not complete, and a whole one is, and so is one with no allow",
        portal_complete(&wired) && !portal_complete(&missing) && portal_complete(&closed));

  // A table with no `allow` accepts nobody: `@enter` is denied, and so is a call into a visit that opened under
  // a table with portal_anyone, once the table has no `allow` again.
  node *gate = make("gate"), *guest = make("guest");
  join(guest, 1, gate, 1, 0);
  setInState(&gate->core, api, &closed);
  portal_expose(&gate->core, "gate", "a gate", PORTAL_NO_ACTIONS, NULL);
  key = portal_open(&guest->core, "gate", 1);
  run();
  check("with no allow, @enter is answered with denied: the host keeps nothing, and its app is told nothing",
        guest->closes == 1 && guest->closed == key && guest->closed_with == PORTAL_DENIED && !gate->opens && !held_on(gate, 1, false) &&
          !gate->calls);
  setInState(&gate->core, api, &anyone);
  key = portal_open(&guest->core, "gate", 1);
  a = portal_call(&guest->core, key, "price", PORTAL_NONE);
  run();
  bool let_in = gate->opens == 1 && guest->entered == 1 && as_uint(body_of(guest, key, a)) == 5;
  setInState(&gate->core, api, &closed);
  b = portal_call(&guest->core, key, "price", PORTAL_NONE);
  run();
  check("portal_anyone lets @enter and a call in; with no allow again, the next call is answered with denied, and the app is "
        "not asked",
        let_in && replied(guest, key, b, PORTAL_DENIED) && gate->calls == 1);

  // ── 7. The actions ──
  // The core handles the calls into "lamp": the action that a call names runs, and its result is the reply.
  printf("7. the actions\n");
  lamp = make("lamp");
  node *user = make("user"), *teller = make("sensor"), *keeper = make("thermostat");
  join(user, 1, lamp, 1, 3);
  portal_expose(&lamp->core, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), &acted);
  key = portal_open(&user->core, "lamp", 1);
  a = portal_call(&user->core, key, "price", PORTAL_NONE);
  run();
  check("an action's value is the reply: it was handed the call and the pointer it was exposed with, and the app was told nothing",
        as_uint(body_of(user, key, a)) == 5 && acted.runs == 1 && acted.context == &acted && acted.who == 3 && !lamp->calls);
  a = portal_call(&user->core, key, "refuse", PORTAL_NONE);
  b = portal_call(&user->core, key, "nothing", PORTAL_NONE);
  run();
  check("an action's code and its text are the error: the text is the message",
        replied(user, key, a, PORTAL_DENIED) && portal_is(body_of(user, key, a), "not now"));
  check("a call that names no action is unknown, with no message",
        replied(user, key, b, PORTAL_UNKNOWN) && !body_of(user, key, b).length && acted.runs == 2);

  int tallies = acted.tallies;
  keep = keeps_tally, quiet = lamp, lose = from_quiet; // it runs, and the frame with its reply is lost
  a = portal_call(&user->core, key, "tally", PORTAL_NONE);
  run();
  bool unanswered = !reply_to(user, key, a);
  portal_tick(&user->core), portal_tick(&lamp->core); // the visitor resends the call, and the host its reply
  run();
  inject(kept.from, kept.to, kept.link, kept.who, kept.bytes, kept.length); // and the frame that first carried it arrives once more, late
  run();
  check("an action runs once when its call comes again: its reply was lost, the call was said again, and its first frame came late",
        unanswered && !keep && acted.tallies == tallies + 1 && as_uint(body_of(user, key, a)) == (uint32_t)tallies + 1);

  a = portal_call(&user->core, key, "overflow", PORTAL_NONE);
  b = portal_call(&user->core, key, "outgrow", PORTAL_NONE);
  run();
  check("an answer too large ends the call failed: one larger than the core's buffer, and one that fits it but no frame",
        replied(user, key, a, PORTAL_FAILED) && replied(user, key, b, PORTAL_FAILED) && !body_of(user, key, a).length &&
          !body_of(user, key, b).length);

  a = portal_call(&user->core, key, "later", PORTAL_NONE);
  run();
  bool waited = !reply_to(user, key, a) && acted.later.index;
  portal_reply(&lamp->core, &acted.later, pack_uint(PORTAL_WRITER(room), 9));
  run();
  check("PORTAL_LATER: nothing is replied until the app ends the call itself, with the ref the action kept",
        waited && as_uint(body_of(user, key, a)) == 9);

  int handed = lamp->calls, asked_back = user->calls;
  portal_expose(&lamp->core, "plain", "a plain one", PORTAL_NO_ACTIONS, NULL);
  uint32_t plain = portal_open(&user->core, "plain", 1);
  a = portal_call(&user->core, plain, "price", PORTAL_NONE);
  b = portal_call(&user->core, key, "greet", PORTAL_NONE);
  run();
  check("a name exposed with no actions hands its calls to the app, and so does a visitor of one with actions, for a call of its host",
        as_uint(body_of(user, plain, a)) == 5 && lamp->calls == handed + 1 && says(user, key, b, "hello user") &&
          user->calls == asked_back + 1);

  static const portal_action unrun[] = { { "price", pricing }, { "broken", NULL } }, unnamed[] = { { NULL, pricing } };
  portal_actions doubted = PORTAL_ACTIONS(lamp_actions);
  doubted.check = says_no;
  acted.context = NULL;
  bool refused = !portal_expose(&keeper->core, "broken", "a broken one", PORTAL_ACTIONS(unrun), NULL) &&
                 !portal_expose(&keeper->core, "nameless", "a nameless one", PORTAL_ACTIONS(unnamed), NULL) &&
                 !portal_expose(&keeper->core, "doubted", "a doubted one", doubted, &acted) && acted.context == &acted;
  check("an action with no function or no name, and a check that says no, refuse the expose: nothing is listened for",
        refused && !keeper->hearing);

  static const portal_action empty[] = { { "price", pricing }, { "", pricing } }, reserved[] = { { "price", pricing }, { "@price", pricing } };
  check("portal_expose returns false for an action whose name is empty or starts with @, and nothing is listened for",
        !portal_expose(&keeper->core, "empty", "an empty one", PORTAL_ACTIONS(empty), NULL) &&
          !portal_expose(&keeper->core, "reserved", "a reserved one", PORTAL_ACTIONS(reserved), NULL) && !keeper->hearing);

  {
    // A name is exposed once: a second portal_expose of it changes nothing. To replace what is exposed, the app unexposes the
    // name first.
    pair p = bumped();
    static uint8_t before[sizeof(portals_core)];
    int runs = acted.runs, twice = unheard; // `unheard` counts an id that is listened for twice
    memcpy(before, &p.s->core, sizeof before);
    since = sent;
    bool again = portal_expose(&p.s->core, "sensor", "another gauge", PORTAL_ACTIONS(sensor_actions), &acted);
    bool same = !memcmp(before, &p.s->core, sizeof before) && p.s->hearing == 1 && unheard == twice && sent == since;
    a = portal_call(&p.v->core, p.key, "bump", PORTAL_NONE);
    b = portal_call(&p.v->core, p.key, "@describe", PORTAL_NONE);
    run();
    check("portal_expose returns false for a name that is already exposed, and changes nothing: its visitor stays, and gets what was "
          "exposed first",
          !again && same && as_uint(body_of(p.v, p.key, a)) == 2 && acted.runs == runs && same_bytes(body_of(p.v, p.key, b), sensor_description));

    portal_unexpose(&p.s->core, "sensor");
    run();
    bool ended = p.v->closes == 1 && p.v->closed == p.key && p.v->closed_with == PORTAL_GONE && !p.s->closes;
    again = portal_expose(&p.s->core, "sensor", "another gauge", PORTAL_ACTIONS(sensor_actions), &acted);
    uint32_t inside = portal_open(&p.v->core, "sensor", 1);
    a = portal_call(&p.v->core, inside, "bump", PORTAL_NONE);
    run();
    check("after portal_unexpose, which ends the visit with gone and no event for the host, the name is exposed with something else, and "
          "the visitor enters again",
          ended && again && as_uint(body_of(p.v, inside, a)) == 5 && acted.runs == runs + 1 && p.s->bumps == 2);
  }

  // The reply to @describe for the sensor and for what the space library exposes,
  // with its type "space", packed by hand, key by key.
  static const char *const sensor_said[] = { "id", "sensor", "description", "a sensor", "actions" };
  static const char *const sensor_names[] = { "read", "echo", "ask", "bump", "close" };
  static const char *const typed_said[] = { "id", "thermostat", "description", "a thermostat", "type", "space", "actions" };
  uint8_t sensor_room[96], typed_room[96];
  portal_writer ws = PORTAL_WRITER(sensor_room), wt = PORTAL_WRITER(typed_room);
  portal_write(&ws, PORTAL_MAP, 3);
  for (size_t i = 0; i < 5; i++) portal_write_text(&ws, sensor_said[i]);
  portal_write(&ws, PORTAL_MAP, 5);
  for (size_t i = 0; i < 5; i++) portal_write_text(&ws, sensor_names[i]), portal_write(&ws, PORTAL_MAP, 0);
  portal_write(&wt, PORTAL_MAP, 4);
  for (size_t i = 0; i < 7; i++) portal_write_text(&wt, typed_said[i]);
  portal_write(&wt, PORTAL_MAP, 0);
  portal_expose(&teller->core, "sensor", "a sensor", PORTAL_ACTIONS(sensor_actions), NULL);
  portal_expose(&keeper->core, "thermostat", "a thermostat", (portal_actions){ "space", lamp_actions, 4, NULL }, NULL);
  check("@describe without a type lists the actions by name, and with one says it and lists none: byte for byte, the test "
        "sensor's and the space library's as packed by hand",
        same_bytes(describing(teller, "sensor"), portal_written(&ws)) && same_bytes(describing(keeper, "thermostat"), portal_written(&wt)));
  portal_unexpose(&teller->core, "sensor");
  portal_expose(&teller->core, "bare", NULL, PORTAL_NO_ACTIONS, NULL);
  check("a name exposed with no description says an empty one",
        same_bytes(describing(teller, "bare"), described(PORTAL_WRITER(sensor_room), "bare", "")));

  a = portal_call(&user->core, key, "crowd", PORTAL_NONE);
  run();
  check("an action that calls back until little room is left, and then answers with more than that room: the call ends failed",
        replied(user, key, a, PORTAL_FAILED) && !body_of(user, key, a).length && user->steps > 1);
  {
    // An action that fills the queue of its caller's connection, with indexes of five bytes, the longest ones. The size of
    // its payload changes how many bytes are left. The call before it was left for later: the action ends that one, or the
    // app does if the reply found no room.
    uint32_t inside = portal_open(&user->core, "lamp", 1);
    run();
    portal_connection *asks = place(user, inside), *hosts = place(lamp, lamp->opened);
    setInState(asks, next, 4000000000u), setInState(hosts, sync, 3999999999u);
    setInState(hosts, next, 4000000000u), setInState(asks, sync, 3999999999u);
    bool once = true;
    int values = 0, failures = 0;
    for (size_t size = 0; size < 24; size++) {
      a = portal_call(&user->core, inside, "later", PORTAL_NONE);
      run();
      int replies = user->reply_count;
      b = portal_call(&user->core, inside, "flood", (portal_bytes){ plenty, size });
      run();
      values += as_uint(body_of(user, inside, b)) == 5, failures += replied(user, inside, b, PORTAL_FAILED);
      once = once && (ended_later || portal_reply(&lamp->core, &acted.later, PORTAL_NONE));
      run();
      once = once && replied(user, inside, a, PORTAL_OK) && user->reply_count == replies + 2;
    }
    check("an action that calls back until no call fits, and ends an earlier call: its own call gets one reply however many "
          "bytes are left, its value or failed",
          once && values && failures && values + failures == 24);
    portal_close(&user->core, inside);
    run();
  }
  {
    // The lamp's connection has used every index below 4294967295: the reply to the visitor's call gets that one, and
    // the reply to the next would need a larger one.
    uint32_t topped = portal_open(&user->core, "lamp", 1);
    run();
    setInState(place(lamp, lamp->opened), next, 4294967295u);
    setInState(place(user, topped), sync, 4294967294u);
    a = portal_call(&user->core, topped, "price", PORTAL_NONE);
    run();
    int ended = lamp->closes;
    since = sent;
    b = portal_call(&user->core, topped, "price", PORTAL_NONE);
    run();
    check("an action's answer that would need an index above the top ends the connection with gone, and its program hears "
          "PORTAL_CLOSE",
          as_uint(body_of(user, topped, a)) == 5 && !reply_to(user, topped, b) && !strcmp(said(since, lamp), "gone") &&
            lamp->closes == ended + 1 && lamp->closed_with == PORTAL_GONE && !strcmp(lamp->reason, "index limit reached") && user->closed == topped);
  }
  {
    // The lamp's node also visits "lamp" on another node, which calls into that visit.
    node *twin = make("lamp");
    join(lamp, 2, twin, 1, 0);
    portal_expose(&twin->core, "lamp", "another lamp", PORTAL_NO_ACTIONS, NULL);
    uint32_t across = portal_open(&lamp->core, "lamp", 2);
    run();
    int runs = acted.runs, handled = lamp->calls;
    uint8_t provided[48];
    lamp->provides = described(PORTAL_WRITER(provided), NULL, "a visitor");
    a = portal_call(&twin->core, twin->opened, "price", PORTAL_NONE);
    b = portal_call(&twin->core, twin->opened, "@describe", PORTAL_NONE);
    run();
    check("a node that exposes a name with actions and visits the same name on another node: a call of that host into the "
          "visit, @describe included, comes to its program as PORTAL_CALL, and no action runs",
          across && as_uint(body_of(twin, twin->opened, a)) == 5 && same_bytes(body_of(twin, twin->opened, b), lamp->provides) &&
            acted.runs == runs && lamp->calls == handled + 2);
    lamp->provides = PORTAL_NONE;
  }
  {
    // A host whose frames have more and more room for entries, from none. A visitor gets the ended frame with failed for
    // as long as the reply to `@enter` fits in no frame, and the host holds nothing for it. Then it enters.
    static portal_api narrow;
    narrow = wired, narrow.pack = padded;
    node *cell = make("cell"), *caller = make("caller");
    setInState(&cell->core, api, &narrow);
    join(caller, 1, cell, 1, 0);
    cell->starts[0] = 50000;
    portal_expose(&cell->core, "cell", "a cell", PORTAL_ACTIONS(lamp_actions), NULL);
    bool rejected = true;
    int rejections = 0;
    uint32_t inside = 0;
    for (padding = PORTAL_FRAME_SIZE - 1; padding && !caller->entered; padding -= !caller->entered) {
      cell->started = 0, caller->closed_with = PORTAL_OK;
      inside = portal_open(&caller->core, "cell", 1);
      run();
      if (caller->entered) continue;
      rejected = rejected && caller->closed_with == PORTAL_FAILED && !held_on(cell, 1, false);
      rejections++;
    }
    check("a visitor whose reply to @enter fits in no frame gets the ended frame with failed, and nothing is kept",
          rejected && rejections > 1 && caller->entered == 1 && held_on(cell, 1, false) == 1);

    // The reply to `@enter` just fits. A reply with a value does not, so it is failed, until the call's index takes one
    // byte more, at 24: then no reply fits, and the connection ends. An action, the core and the app reply in turn.
    static const char *const replied_by[] = { "price", "@ping", "nothing" };
    bool each = true;
    for (int i = 0; i < 3; i++) {
      int made = 0, replies = caller->reply_count, over = caller->closes;
      if (i) { // the visitor enters again
        portal_unexpose(&cell->core, "cell");
        portal_expose(&cell->core, "cell", "a cell", PORTAL_NO_ACTIONS, NULL);
        cell->started = 0;
        inside = portal_open(&caller->core, "cell", 1);
      }
      for (; caller->closes == over && made < 100; made++) portal_call(&caller->core, inside, replied_by[i], PORTAL_NONE), run();
      each = each && made == 23 && caller->reply_count == replies + 22 && caller->closed == inside && caller->closed_with == PORTAL_FAILED &&
             !held_on(cell, 1, false);
    }
    check("a reply that fits in no frame, not even failed: the connection ends with failed, and every call before it got one reply. "
          "The host's app is notified, except when it gave that reply itself",
          each && cell->closes == 2);
  }

  // ── 8. The application's replies, a link that has ended, and values ──
  printf("8. the program's replies, a link that is over, and values\n");
  {
    // A reply from the application that can never fit, to a call that an action left for later.
    a = portal_call(&user->core, key, "later", PORTAL_NONE);
    run();
    portal_call(&lamp->core, acted.later.connection, "progress", PORTAL_NONE); // an entry of the lamp's that is waiting
    since = sent;
    bool kept_back = !portal_reply(&lamp->core, &acted.later, (portal_bytes){ plenty, sizeof plenty });
    portal_flush(&lamp->core);
    const packet *f = from_since(since, lamp);
    check("a reply of the program's while an entry of its side waits to be confirmed is false, and nothing is said",
          kept_back && seen_of(f).count == 1 && portal_is(entry_of(f, 0).name, "progress") && !reply_to(user, key, a));
    run();
    bool ends_it = portal_reply(&lamp->core, &acted.later, (portal_bytes){ plenty, sizeof plenty });
    run();
    check("a reply of the program's that can never fit ends the call failed, and portal_reply is true",
          ends_it && replied(user, key, a, PORTAL_FAILED) && !body_of(user, key, a).length);

    a = portal_call(&user->core, key, "later", PORTAL_NONE);
    run();
    bool fine = portal_fail(&lamp->core, &acted.later, PORTAL_OK, "all is well");
    run();
    b = portal_call(&user->core, key, "later", PORTAL_NONE);
    run();
    fine = fine && portal_fail(&lamp->core, &acted.later, PORTAL_LATER, NULL);
    run();
    check("portal_fail with PORTAL_OK ends the call failed, with its message; with PORTAL_LATER, failed and none",
          fine && replied(user, key, a, PORTAL_FAILED) && portal_is(body_of(user, key, a), "all is well") && replied(user, key, b, PORTAL_FAILED) &&
            !body_of(user, key, b).length);
  }
  {
    // A link that has ended, on a node with two connections on that link and one on another.
    node *hub = make("hub"), *here = make("here"), *there = make("there");
    join(here, 1, hub, 1, 0);
    join(there, 1, hub, 2, 0);
    portal_expose(&hub->core, "hub", "a hub", PORTAL_NO_ACTIONS, NULL);
    uint32_t once = portal_open(&here->core, "hub", 1), twice = portal_open(&here->core, "hub", 1), apart = portal_open(&there->core, "hub", 1);
    run();
    since = sent;
    told_count = 0;
    portal_link_ended(&hub->core, 1, "the link ended", tell_close);
    bool silent = count_since(since, hub) == 0;
    a = portal_call(&there->core, apart, "price", PORTAL_NONE);
    run();
    check("portal_link_ended with two connections on a link and one on another: a PORTAL_CLOSE with gone and the message told for "
          "each of the two, and nothing sent; the one on the other link goes on",
          once && twice && told_count == 2 && silent && closes_told[0].type == PORTAL_CLOSE && closes_told[1].type == PORTAL_CLOSE &&
            closes_told[0].code == PORTAL_GONE && closes_told[1].code == PORTAL_GONE && portal_is(closes_told[0].body, "the link ended") &&
            closes_told[0].ref.connection != closes_told[1].ref.connection && !held_on(hub, 1, false) && as_uint(body_of(there, apart, a)) == 5);

    // The visitor's link 1 ends while it holds its two visits on it and one on its link 2. At each close it is notified
    // of, it enters "hub" again on link 1.
    join(here, 2, there, 2, 0);
    portal_expose(&there->core, "there", "a there", PORTAL_NO_ACTIONS, NULL);
    uint32_t beside = portal_open(&here->core, "there", 2);
    run();
    since = sent;
    told_count = 0;
    portal_link_ended(&here->core, 1, "the link ended", tell_close_and_enter);
    check("portal_link_ended while the program enters again on that link at each close it is told of: the call returns, the two "
          "visits the link held are over and told, the one on the other link goes on, and the two new visits stay, waiting to enter",
          told_count == 2 && closes_told[0].ref.connection == once && closes_told[1].ref.connection == twice &&
            getFromState(place(here, once), handle) != once && getFromState(place(here, twice), handle) != twice &&
            held_on(here, 1, true) == 2 && getFromState(place(here, beside), handle) == beside && count_since(since, here) == 0);

    // The same link ends once more, with no `told` callback: the two new visits end anyway.
    since = sent;
    portal_link_ended(&here->core, 1, "the link ended", NULL);
    check("portal_link_ended with nobody to tell: the connections on the link end all the same, and nothing is sent",
          !held_on(here, 1, false) && getFromState(place(here, beside), handle) == beside && count_since(since, here) == 0);

    // Its link 2 ends, with no message.
    since = sent;
    told_count = 0;
    portal_link_ended(&here->core, 2, NULL, tell_close);
    check("portal_link_ended with no message: the PORTAL_CLOSE it tells has gone and no message, and nothing is sent",
          told_count == 1 && closes_told[0].type == PORTAL_CLOSE && closes_told[0].code == PORTAL_GONE && !closes_told[0].body.at &&
            !closes_told[0].body.length && closes_told[0].ref.connection == beside && !held_on(here, 2, false) && count_since(since, here) == 0);
  }
  {
    // What portal_read_int and portal_read_bool reject, each item on its own: the reader fails, and stays failed.
    static const struct {
      bool boolean; // true for what portal_read_bool rejects, false for what portal_read_int rejects
      size_t size;
      uint8_t bytes[9];
    } refusals[] = { { false, 5, { 0x1a, 0x80, 0x00, 0x00, 0x00 } }, { false, 5, { 0x3a, 0x80, 0x00, 0x00, 0x00 } },
                     { false, 9, { 0x1b, 0, 0, 0, 0, 0, 0, 0, 1 } }, { false, 2, { 0x61, 'x' } }, { false, 1, { 0xf5 } }, { false, 0, { 0 } },
                     { true, 2, { 0xf8, 0x15 } }, { true, 3, { 0xf9, 0x00, 0x15 } }, { true, 1, { 0x15 } }, { true, 1, { 0xf6 } }, { true, 0, { 0 } } };
    bool refused_all = true;
    for (size_t i = 0; i < sizeof refusals / sizeof *refusals; i++) {
      portal_reader r = portal_reader_of((portal_bytes){ refusals[i].bytes, refusals[i].size });
      if (refusals[i].boolean) portal_read_bool(&r);
      else portal_read_int(&r);
      refused_all = refused_all && !r.at && !portal_read_int(&r) && !r.at;
    }
    check("portal_read_int refuses 2147483648, -2147483649, a 64-bit number, a text, true and nothing, and portal_read_bool true in "
          "two bytes, a half float, 21, null and nothing: the reader fails, and stays failed",
          refused_all);

    static const uint8_t ends[] = { 0x3a, 0x7f, 0xff, 0xff, 0xff, 0x1a, 0x7f, 0xff, 0xff, 0xff, 0x20, 0x00, 0xf4, 0xf5 };
    uint8_t values[16];
    portal_writer w = PORTAL_WRITER(values);
    portal_write_int(&w, INT32_MIN), portal_write_int(&w, INT32_MAX), portal_write_int(&w, -1), portal_write_int(&w, 0);
    portal_write_bool(&w, false), portal_write_bool(&w, true);
    portal_reader r = portal_reader_of(portal_written(&w));
    check("portal_write_int at both ends of int32_t, at -1 and at 0, and portal_write_bool: CBOR's bytes for them, which read back",
          same_bytes(portal_written(&w), (portal_bytes){ ends, sizeof ends }) && portal_read_int(&r) == INT32_MIN && portal_read_int(&r) == INT32_MAX &&
            portal_read_int(&r) == -1 && portal_read_int(&r) == 0 && !portal_read_bool(&r) && portal_read_bool(&r) && r.at && r.at == r.end);

    static const uint8_t hello[] = { 0x65, 'h', 'e', 'l', 'l', 'o' }; // the text string "hello", packed
    uint8_t small[4] = { 0 };
    portal_writer tight = PORTAL_WRITER(small);
    portal_write_packed(&tight, (portal_bytes){ hello, sizeof hello });
    check("portal_write_packed into a writer with too little room writes nothing and counts, and portal_written is PORTAL_NONE",
          !portal_written(&tight).at && tight.length == sizeof hello && !small[0]);
  }

  if (frames_out) fclose(frames_out);
  printf("---\n%s, %d checks\n", failed ? "FAIL" : "PASS", checks);
  return failed ? 1 : 0;
}
