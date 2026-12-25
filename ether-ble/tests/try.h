// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// What the two tests of the BLE ether share: "lamp", which a device exposes, a visitor that enters it, and the air
// between them. The visitor is the BLE ether over a fake stack, whose `send` puts a packet in a list and whose
// `receive` takes the next one from the list the other side fills. Each side runs the loop of ether.h,
// ether_step, one step at a time, when something is waiting for it, and both do when the air is empty and
// something is still awaited. Each test defines how its device takes a step: `device_moves` when the air holds
// something for it, `device_rests` after a second in which nothing arrived. Each test is a separate program that
// includes this once.
#include "ether-ble.h"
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

static int verdict(const char *of) {
  if (failed) printf("%d of the %d checks of %s are NOT right\n", failed, checks, of);
  else printf("all %d checks of %s are right\n", checks, of);
  return failed ? 1 : 0;
}

// ── the air: what is on its way, a list for each direction ───────────────────

// A packet on a link, or with size 0 the end of the link.
typedef struct {
  uint32_t link;
  size_t size;
  uint8_t bytes[ETHER_BLE_PACKET_SIZE];
} packet;

typedef struct {
  packet packets[512];
  size_t count;
  uint32_t last;     // the link served last: the next packet is from another link if one is waiting, so links mix
  unsigned switches; // packets that arrived after a packet of another link
} air;

static air to_device, to_visitor;

static void post(air *a, uint32_t link, const uint8_t *bytes, size_t size) {
  if (a->count == sizeof a->packets / sizeof *a->packets || size > ETHER_BLE_PACKET_SIZE) exit(3); // the test's air is too small
  a->packets[a->count] = (packet){ link, size, { 0 } };
  if (size) memcpy(a->packets[a->count].bytes, bytes, size);
  a->count++;
}

// Takes the oldest packet of a link other than the one served last, or else the oldest. Returns false if none is
// waiting.
static bool next_packet(air *a, packet *p) {
  size_t at = 0;
  if (!a->count) return false;
  while (at < a->count && a->packets[at].link == a->last) at++;
  if (at == a->count) at = 0;
  *p = a->packets[at];
  memmove(a->packets + at, a->packets + at + 1, (a->count - at - 1) * sizeof *p);
  a->count--;
  a->switches += p->link != a->last;
  a->last = p->link;
  return true;
}

// Removes the packets of a link that ended.
static void clear(air *a, uint32_t link) {
  size_t kept = 0;
  for (size_t i = 0; i < a->count; i++)
    if (a->packets[i].link != link) a->packets[kept++] = a->packets[i];
  a->count = kept;
}

// ── the fake stack ───────────────────────────────────────────────────────────

// One side's stack: what `room` returns, what happens to the packets passed to `send`, and where `receive` reads from.
typedef struct {
  air *from, *to; // what it receives, and where its packets go
  size_t room;
  unsigned lose;  // every lose-th packet is lost on the way, or none if 0
  unsigned fail;  // `send` returns false for the fail-th packet from now, or never if 0
  unsigned sent;  // the packets passed to `send`
  uint32_t copy;  // every packet of link 1 is also sent on this link, or none if 0
  packet taken;   // what `receive` returned last, which stays until the next call
  // The `who` that `receive` reports for the packets on each link: 0, for nobody, unless a test sets it.
  uint32_t who[4];
} made_up;

static size_t made_up_room(ether_ble *ble, uint32_t link) {
  (void)link;
  return ((made_up *)ble->context)->room;
}
static bool made_up_send(ether_ble *ble, uint32_t link, const uint8_t *bytes, size_t size) {
  made_up *side = ble->context;
  side->sent++;
  if (side->fail && !--side->fail) return false;
  if (!side->lose || side->sent % side->lose) post(side->to, link, bytes, size);
  if (side->copy && link == 1) post(side->to, side->copy, bytes, size);
  return true;
}
static bool made_up_receive(ether_ble *ble, uint32_t *link, uint32_t *who, const uint8_t **bytes, size_t *size, int32_t wait_ms) {
  made_up *side = ble->context;
  (void)wait_ms; // nothing waits here: an empty list is a silence
  if (!next_packet(side->from, &side->taken)) return false;
  *link = side->taken.link;
  *who = side->who[side->taken.link];
  *bytes = side->taken.bytes;
  *size = side->taken.size;
  return true;
}
static const ether_ble_stack made_up_stack = { made_up_room, made_up_send, made_up_receive };

// ── the cores ────────────────────────────────────────────────────────────────

static uint32_t random32(void) { // good enough for a test, not for a device
  static uint32_t seed = 2463534242u;
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed;
}
static const portal_api api = ETHER_API(portal_anyone, random32);

// ── what the device exposes: "lamp", with `echo`, which returns its payload, and `hello`, which returns a string ──

static const uint8_t hello[] = { 0x65, 'h', 'e', 'l', 'l', 'o' }; // the string "hello", packed

// What the device's handle callback received: the number of visitor connections that opened and that ended, the
// latest open, and the latest close's code and message. Also how often the lamp's actions served a call.
static unsigned served, opens, closes;
static portal_event last_open;
static portal_code closed_with;
static char closed_saying[64];

static portal_code echo(const portal_event *call, portal_writer *answer, const void *context) {
  (void)context;
  served++;
  portal_write_packed(answer, call->body);
  return PORTAL_OK;
}
static portal_code greet(const portal_event *call, portal_writer *answer, const void *context) {
  (void)call, (void)context;
  served++;
  portal_write_text(answer, "hello");
  return PORTAL_OK;
}
static const portal_action lamp_actions[] = { { "echo", echo }, { "hello", greet } };

// What @describe returns, packed by hand: { "id": "lamp", "description": "a lamp", "actions": { "echo": {}, "hello": {} } }
static portal_bytes about(void) {
  static const char *const said[] = { "id", "lamp", "description", "a lamp", "actions" };
  static uint8_t room[64];
  portal_writer w = PORTAL_WRITER(room);
  portal_write(&w, PORTAL_MAP, 3);
  for (size_t i = 0; i < 5; i++) portal_write_text(&w, said[i]);
  portal_write(&w, PORTAL_MAP, 2);
  portal_write_text(&w, "echo");
  portal_write(&w, PORTAL_MAP, 0);
  portal_write_text(&w, "hello");
  portal_write(&w, PORTAL_MAP, 0);
  return portal_written(&w);
}

static void serve(const portal_event *event, portals_core *core) {
  (void)core;
  if (event->type == PORTAL_OPEN) {
    opens++;
    last_open = *event;
  }
  if (event->type == PORTAL_CLOSE) {
    closes++;
    closed_with = event->code;
    snprintf(closed_saying, sizeof closed_saying, "%.*s", (int)event->body.length, event->body.at ? (const char *)event->body.at : "");
  }
}

// ── the visitor ──────────────────────────────────────────────────────────────

// A call made by the visitor, and its reply.
typedef struct {
  uint32_t connection, index; // index 0: no call is awaited
  unsigned replies;
  portal_code code;
  size_t length;
  uint8_t body[PORTAL_FRAME_SIZE];
} awaited;

static awaited calls[2];
static uint32_t entering[2]; // visits that have neither opened nor closed yet
static unsigned visitor_opens, visitor_closes;
static portal_code visitor_closed_with;

static void hear(const portal_event *event, portals_core *core) {
  (void)core;
  for (size_t i = 0; i < 2; i++) {
    awaited *a = &calls[i];
    if (event->type == PORTAL_REPLY && a->index && event->ref.connection == a->connection && event->ref.index == a->index) {
      a->replies++;
      a->code = event->code;
      a->length = event->body.length;
      if (a->length) memcpy(a->body, event->body.at, a->length);
    }
    if ((event->type == PORTAL_OPEN || event->type == PORTAL_CLOSE) && event->ref.connection == entering[i]) entering[i] = 0;
  }
  visitor_opens += event->type == PORTAL_OPEN;
  if (event->type == PORTAL_CLOSE) {
    visitor_closes++;
    visitor_closed_with = event->code;
  }
}

static portals_core visitor;
static made_up visitor_side = { .from = &to_visitor, .to = &to_device, .room = 20 };
static ether_ble visitor_ble;
static ether *visitor_ether; // the visitor's BLE ether, set up by start

static uint8_t pattern[600]; // the bytes of the payloads

static portal_bytes some(size_t from, size_t length) {
  return (portal_bytes){ pattern + from, length };
}

// Before anything else: the payloads' bytes, and the visitor's ether over its stack, plugged into its core.
// Returns false if the table is not complete.
static bool start(void) {
  for (size_t i = 0; i < sizeof pattern; i++) pattern[i] = (uint8_t)(i * 7 + 3);
  visitor_ether = ether_ble_init(&visitor_ble, &made_up_stack);
  visitor_ble.context = &visitor_side;
  if (!ether_plug(visitor_ether, &visitor, &api)) return false;
  ether_on_event(visitor_ether, hear);
  return true;
}

static bool waits(void) {
  return entering[0] || entering[1] || (calls[0].index && !calls[0].replies) || (calls[1].index && !calls[1].replies);
}

// Enters "lamp" through a link, as visit `slot`. The loop sends what it queues.
static uint32_t enter(size_t slot, uint32_t link) {
  return entering[slot] = portal_open(&visitor, "lamp", link);
}

// Calls an action, as call `slot`. The loop sends it.
static void ask(size_t slot, uint32_t connection, const char *method, portal_bytes payload) {
  calls[slot] = (awaited){ connection, portal_call(&visitor, connection, method, payload), 0, PORTAL_OK, 0, { 0 } };
}

// Returns true if call `slot` got exactly one reply, with this code and body.
static bool answered(size_t slot, portal_code code, portal_bytes body) {
  const awaited *a = &calls[slot];
  return a->index && a->replies == 1 && a->code == code && a->length == body.length && (!body.length || !memcmp(a->body, body.at, body.length));
}

// ── the loop ─────────────────────────────────────────────────────────────────

static uint32_t now; // the clock, in milliseconds. It moves on where a test lets a second pass

static bool device_moves(void);
static void device_rests(void);

// Steps the device until the air holds nothing for it, at most 1,000 times.
static void device_reads(void) {
  for (int i = 0; i < 1000 && device_moves(); i++) continue;
}

// Steps each side whose air holds something, until the air is empty and the visitor is waiting for nothing.
// While the air is empty and something is still awaited, a second passes and both sides step, at most `rests`
// times. Returns false if something is still awaited, or after 5,000 steps.
static bool settle(int rests) {
  for (int moves = 0; moves < 5000; moves++) {
    bool moved = device_moves();
    if (to_visitor.count) {
      moved = true;
      ether_step(visitor_ether, now, 1000);
    }
    if (moved) continue;
    if (!waits()) return true;
    if (rests-- <= 0) return false;
    device_rests();
    ether_step(visitor_ether, now, 1000);
  }
  return false;
}

// Enters through a link, then calls @describe, `hello`, and `echo` with a payload of each size. Returns the visit
// if it opened and each call got exactly one reply, with the expected code and body, or 0 otherwise.
static uint32_t visit_and_call(uint32_t link, const size_t *sizes, size_t count) {
  unsigned opened = visitor_opens;
  uint32_t visit = enter(0, link);
  bool right = settle(400) && visitor_opens == opened + 1;
  ask(0, visit, "@describe", PORTAL_NONE);
  right = settle(400) && answered(0, PORTAL_OK, about()) && right;
  ask(0, visit, "hello", PORTAL_NONE);
  right = settle(400) && answered(0, PORTAL_OK, (portal_bytes){ hello, sizeof hello }) && right;
  for (size_t i = 0; i < count; i++) {
    ask(0, visit, "echo", some(0, sizes[i]));
    right = settle(400) && answered(0, PORTAL_OK, some(0, sizes[i])) && right;
  }
  calls[0].index = 0;
  return right ? visit : 0;
}
