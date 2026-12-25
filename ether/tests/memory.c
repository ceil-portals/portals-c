// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the shape of an ether with a second ether: a tiny one that exists only in this program, two ends in
// memory with a list of frames in each direction, which can lose a frame and end the link. A host and a visitor,
// each a core over one end, run the loop of ether.h, ether_step, once per step for each side. The clock is this
// program's own. Each test prints one line. It exits with 1 if any test fails.
#include "ether.h"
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

// ── the tiny ether ───────────────────────────────────────────────────────────

// The clock, in milliseconds. It moves on only in a poll that waits, up to the moment when a frame arrives at either end.
static uint32_t now, latency; // and how long a frame is on its way

// What arrived at an end: a frame, or the end of its link.
typedef struct {
  uint32_t link;
  bool ended;
  size_t length;
  uint8_t frame[PORTAL_FRAME_SIZE];
  uint32_t at; // when it arrives
} item;

// A listen or unlisten call that the core made on an end.
typedef struct {
  bool listen; // listen, or unlisten
  char id[40];
  uint32_t link;
} asked;

typedef struct memory memory;
struct memory {
  ether base;     // first: an end is an ether
  memory *other;  // the end its frames go to
  item items[16]; // what arrived, oldest first
  size_t count;
  item taken;     // what was passed on last: the core reads it in place
  item last;      // the frame that this end sent last, and when
  uint32_t last_at;
  item again;     // a frame that arrives here every `every` ms, if that is not 0, and the next time at `at`
  uint32_t every, at;
  unsigned listened, sent, lose, gone; // ids listened for; frames sent; the lose-th from now is lost; frames dropped unheard
  asked log[8];
  size_t logged;
};

static unsigned dropped; // items for which a list had no room
static void put(memory *to, item what) {
  if (to->count == sizeof to->items / sizeof *to->items) dropped++;
  else to->items[to->count++] = what;
}

static void note(memory *here, bool listen, portal_bytes id, uint32_t link) {
  asked *a = &here->log[here->logged++ % 8];
  a->listen = listen;
  snprintf(a->id, sizeof a->id, "%.*s", (int)id.length, id.at ? (const char *)id.at : "");
  a->link = link;
  here->listened = listen ? here->listened + 1 : here->listened - 1;
}

static void memory_listen(ether *e, portal_bytes id, uint32_t link) {
  note((memory *)e, true, id, link);
}

static void memory_unlisten(ether *e, portal_bytes id, uint32_t link) {
  note((memory *)e, false, id, link);
}

static void memory_send(ether *e, uint32_t link, const uint8_t *frame, size_t length) {
  memory *here = (memory *)e;
  item what = { link, false, length, { 0 }, now + latency };
  if (length > sizeof what.frame) exit(3);
  memcpy(what.frame, frame, length);
  here->last = what;
  here->last_at = now;
  here->sent++;
  if (here->lose && !--here->lose) return; // lost on the way
  put(here->other, what);
}

// Returns how long it takes until the oldest item arrives at an end, and at most `wait`.
static uint32_t until(const memory *end, uint32_t wait) {
  int32_t left = end->count ? (int32_t)(end->items[0].at - now) : INT32_MAX;
  return left <= 0 ? 0 : (uint32_t)left < wait ? (uint32_t)left : wait;
}

// Passes on the oldest item once it has arrived. Before that, the poll waits until an item arrives at either end, until
// `again` arrives, or for its whole time. The sender's identity, as reported by the ether, is the number of its link.
static bool memory_poll(ether *e, int32_t wait_ms) {
  memory *here = (memory *)e;
  if (!here->count && here->every && here->at - now <= (uint32_t)wait_ms) {
    now = here->at;
    here->at += here->every;
    here->again.at = now;
    put(here, here->again);
  }
  now += until(here, until(here->other, (uint32_t)wait_ms));
  if (!here->count || until(here, 1)) return false;
  here->taken = here->items[0];
  memmove(here->items, here->items + 1, --here->count * sizeof *here->items);
  if (!here->listened) {
    here->gone++;
    return false;
  }
  if (here->taken.ended) ether_ended(e, here->taken.link, "the link ended");
  else ether_receive(e, here->taken.link, here->taken.link, here->taken.frame, here->taken.length);
  return true;
}

// The link ends, at both ends, after the items already queued at each.
static void end_link(memory *one, memory *other, uint32_t link) {
  item over = { link, true, 0, { 0 }, now };
  put(one, over);
  put(other, over);
}

// ── the cores ────────────────────────────────────────────────────────────────

static uint32_t random32(void) { // good enough for a test, not for a device
  static uint32_t seed = 2463534242u;
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed;
}

// The host accepts every visitor except one whose identity, as reported by the ether, is 2.
static bool allow(const portal_event *call, portals_core *core) {
  (void)core;
  return call->who != 2;
}

static const portal_api api = ETHER_API(allow, random32);
static portals_core host, visitor;
static memory host_end, visitor_end;
#define MEMORY { .listen = memory_listen, .unlisten = memory_unlisten, .send = memory_send, .poll = memory_poll }
static memory host_end = { .base = MEMORY, .other = &visitor_end };
static memory visitor_end = { .base = MEMORY, .other = &host_end };

// The lamp's one action: it returns its payload.
static portal_code echo(const portal_event *call, portal_writer *answer, const void *context) {
  (void)context;
  portal_write_packed(answer, call->body);
  return PORTAL_OK;
}
static const portal_action lamp_actions[] = { { "echo", echo } };

// What @describe returns, packed by hand: { "id": "lamp", "description": "a lamp", "actions": { "echo": {} } }
static portal_bytes about(void) {
  static const char *const said[] = { "id", "lamp", "description", "a lamp", "actions" };
  static uint8_t room[48];
  portal_writer w = PORTAL_WRITER(room);
  portal_write(&w, PORTAL_MAP, 3);
  for (size_t i = 0; i < 5; i++) portal_write_text(&w, said[i]);
  portal_write(&w, PORTAL_MAP, 1);
  portal_write_text(&w, "echo");
  portal_write(&w, PORTAL_MAP, 0);
  return portal_written(&w);
}

static const uint8_t name[] = { 0x67, 'v', 'i', 's', 'i', 't', 'o', 'r' }; // the string "visitor", packed

// What each side's handle callback received.
typedef struct {
  unsigned opens, closes, calls;
  uint32_t opened;         // the connection of the latest open
  portal_code closed_with; // the latest close: its code and message
  char closed_saying[48];
  uint32_t asked;          // the call this side is waiting for, and its reply
  unsigned replies;
  portal_code code;
  size_t length;
  uint8_t answer[PORTAL_FRAME_SIZE];
} told;
static told host_told, visitor_told;

// The events of either side. The core serves the host's lamp; the visitor replies to `name` with "visitor".
static void handle(const portal_event *event, portals_core *core) {
  told *t = core == &host ? &host_told : &visitor_told;
  bool named = portal_is(event->method, "name");
  if (event->type == PORTAL_OPEN) {
    t->opens++;
    t->opened = event->ref.connection;
  }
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
  if (event->type == PORTAL_CALL) {
    t->calls++;
    if (named) portal_reply(core, &event->ref, (portal_bytes){ name, sizeof name });
    else portal_fail(core, &event->ref, PORTAL_UNKNOWN, NULL);
  }
}

static void ask(told *t, portals_core *core, uint32_t connection, const char *method, portal_bytes payload) {
  t->asked = portal_call(core, connection, method, payload);
  t->replies = 0;
}

static bool answered(const told *t, portal_bytes body) {
  return t->asked && t->replies == 1 && t->code == PORTAL_OK && t->length == body.length &&
         (!body.length || !memcmp(t->answer, body.at, body.length));
}

// An event callback of a visitor that calls without a pause: it makes its next call when it gets the reply to the last one.
static unsigned replies;
static void call_on(const portal_event *event, portals_core *core) {
  if (event->type != PORTAL_REPLY) return;
  replies++;
  portal_call(core, event->ref.connection, "echo", PORTAL_NONE);
}

// The loop of ether.h: each step runs it once for each side.
static void steps(int count) {
  while (count-- > 0) {
    ether_step(&host_end.base, now, 1000); // every second, unacknowledged entries are resent
    ether_step(&visitor_end.base, now, 1000);
  }
}

// The same, until no frame is on its way: at most 100 times.
static void settle(void) {
  int left = 100;
  do steps(1);
  while (--left && (host_end.count || visitor_end.count));
}

// ── a host with a busy visitor ───────────────────────────────────────────────

// The host's table once its ticks are counted: the core's own members, with a `repeat` that counts its calls.
static portal_api counting;
static unsigned ticks;
static uint32_t ticked; // the time of the last one
static void count(portals_core *core) {
  ticks++;
  ticked = now;
  api.repeat(core);
}

// Runs the host's loop until its core has been ticked `most` times, or a frame is on its way to the visitor, for at
// most 20 seconds and 1,000 steps. The clock can stand still if the ether never ticks the core.
static void host_runs(unsigned most) {
  uint32_t start = now;
  ticks = 0;
  for (int i = 0; i < 1000 && ticks < most && !visitor_end.count && now - start < 20000; i++) ether_step(&host_end.base, now, 1000);
}

// The visitor reads what has arrived, and sends what it has to send. No time passes, and its core is not ticked.
static void visitor_reads(void) {
  for (size_t left = visitor_end.count; left; left--) visitor_end.base.poll(&visitor_end.base, 0);
  portal_flush(&visitor);
}

// A visitor enters, and the host reads its frame in its next step. Returns true if the visit opened.
static bool enters(void) {
  unsigned opens = visitor_told.opens;
  portal_open(&visitor, "lamp", 1);
  portal_flush(&visitor);
  ether_step(&host_end.base, now, 1000);
  visitor_reads();
  return visitor_told.opens == opens + 1;
}

// The id that one of the visitor's visits uses, while it lasts.
static void id_of(uint32_t visit, char *id, size_t size) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *c = &getFromState(&visitor, connections)[i];
    if (visit && getFromState(c, handle) == visit) snprintf(id, size, "%.*s", (int)getFromState(c, id_length), getFromState(c, id));
  }
}

// The number of a core's slots that hold a connection.
static int taken(portals_core *core) {
  int count = 0;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) count += getFromState(&getFromState(core, connections)[i], handle) != 0;
  return count;
}

static bool is(const asked *a, bool listen, const char *id, uint32_t link) {
  return a->listen == listen && !strcmp(a->id, id) && a->link == link;
}

// ── calls without a pause ────────────────────────────────────────────────────

// A frame takes 20 ms, so a visitor that calls without a pause makes 25 calls a second, and both cores are ticked every
// second. The frames that a tick resends must not stay on the wire.
static void calls_without_a_pause(void) {
  unsigned frames[10], most = 0;
  memset(&host, 0, sizeof host);
  memset(&visitor, 0, sizeof visitor);
  host_end = (memory){ .base = MEMORY, .other = &visitor_end };
  visitor_end = (memory){ .base = MEMORY, .other = &host_end };
  setInState(&host, context, &host_told);
  setInState(&visitor, context, &visitor_told);
  ether_plug(&host_end.base, &host, &api);
  ether_plug(&visitor_end.base, &visitor, &api);
  ether_on_event(&host_end.base, handle);
  ether_on_event(&visitor_end.base, handle);
  portal_expose(&host, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
  uint32_t lamp = portal_open(&visitor, "lamp", 1);
  settle();
  latency = 20;
  ether_on_event(&visitor_end.base, call_on);
  portal_call(&visitor, lamp, "echo", PORTAL_NONE);
  for (int i = 0; i < 1000 && replies < 25; i++) steps(1);
  uint32_t start = now;
  for (unsigned tenth = 0; tenth < 10; tenth++) {
    unsigned enough = replies + 250, before = host_end.sent + visitor_end.sent;
    for (int i = 0; i < 10000 && replies < enough && host_end.count + visitor_end.count <= 12 && now - start < 200000; i++) {
      steps(1);
      if (host_end.count + visitor_end.count > most) most = (unsigned)(host_end.count + visitor_end.count);
    }
    frames[tenth] = host_end.sent + visitor_end.sent - before;
  }
  latency = 0;
  check(replies == 25 + 2500 && now - start == 100000 && frames[9] == frames[0] && most <= 4,
        "2,500 calls without a pause, in %u seconds with a tick every second: %u frames for the first 250 and %u for the last, at most %u on "
        "their way at a time", (unsigned)(now - start) / 1000, frames[0], frames[9], most);
}

int main(void) {
  static const uint8_t hello[] = { 0x65, 'h', 'e', 'l', 'l', 'o' };
  portal_bytes payload = { hello, sizeof hello };
  char id[40] = "", denied_id[40] = "";
  portal_api missing = api;
  missing.random = NULL;
  setInState(&host, context, &host_told); // each core's context, the application's own (here, this test's)
  setInState(&visitor, context, &visitor_told);
  bool refused = !ether_plug(&host_end.base, &host, &missing) && !getFromState(&host, api) && !host_end.base.core;
  if (!ether_plug(&host_end.base, &host, &api) || !ether_plug(&visitor_end.base, &visitor, &api)) return 3;
  ether_on_event(&host_end.base, handle);
  ether_on_event(&visitor_end.base, handle);
  check(refused, "ether_plug refuses a table with a member left out, and plugs nothing");
  check(getFromState(&host, api) == &api && getFromState(&host, ether) == &host_end.base &&
          getFromState(&visitor, api) == &api && getFromState(&visitor, ether) == &visitor_end.base,
        "ether_plug: each core gets its table, and its ether pointer is its ether");
  check(getFromState(&host, context) == &host_told && getFromState(&visitor, context) == &visitor_told,
        "ether_plug leaves each core's context as the program set it");

  uint32_t visit = portal_open(&visitor, "lamp", 1);
  id_of(visit, id, sizeof id);
  steps(4);
  check(visit && host_end.gone == 2 && !host_end.sent && !host_told.opens && !taken(&host) && !visitor_told.closes,
        "while nothing is listened for, poll hands nothing on: the %u frames sent to the host meanwhile are gone", host_end.gone);

  portal_expose(&host, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
  portal_expose(&host, "fan", "a fan", PORTAL_ACTIONS(lamp_actions), NULL);
  portal_unexpose(&host, "fan");
  bool listens = host_end.logged == 3 && is(&host_end.log[0], true, "lamp", 0) && is(&host_end.log[1], true, "fan", 0) &&
                 is(&host_end.log[2], false, "fan", 0) && host_end.listened == 1 && strlen(id) == 16 && visitor_end.logged == 1 &&
                 is(&visitor_end.log[0], true, id, 1);
  steps(4);
  bool entered = visitor_told.opens == 1 && host_told.opens == 1;
  ask(&visitor_told, &visitor, visit, "@describe", PORTAL_NONE);
  steps(4);
  bool described = answered(&visitor_told, about());
  ask(&visitor_told, &visitor, visit, "echo", payload);
  steps(4);
  bool echoed = answered(&visitor_told, payload);
  ask(&host_told, &host, host_told.opened, "name", PORTAL_NONE);
  steps(4);
  bool named = answered(&host_told, (portal_bytes){ name, sizeof name });
  portal_close(&visitor, visit);
  steps(2);
  bool left = host_told.closes == 1 && host_told.closed_with == PORTAL_GONE && !strcmp(host_told.closed_saying, "left");
  check(entered && described && echoed && named && left && !host_told.calls,
        "entering, @describe, a call each way with its reply, and leaving; the lamp's action answered, and its program was told of no call");
  check(listens && visitor_end.logged == 2 && is(&visitor_end.log[1], false, id, 1) && !visitor_end.listened,
        "listen at each expose with the name on every link, unlisten at unexpose; listen at portal_open with the visitor's own "
        "id and its link, unlisten when the visit ends");

  uint32_t denied = portal_open(&visitor, "lamp", 2);
  unsigned closes = visitor_told.closes;
  id_of(denied, denied_id, sizeof denied_id);
  steps(3);
  check(denied && visitor_told.closes == closes + 1 && visitor_told.closed_with == PORTAL_DENIED && visitor_end.logged == 4 &&
          is(&visitor_end.log[2], true, denied_id, 2) && is(&visitor_end.log[3], false, denied_id, 2) && !visitor_end.listened,
        "a visitor that allow does not let in gets PORTAL_CLOSE with denied, and unlisten follows");

  visit = portal_open(&visitor, "lamp", 1);
  steps(4);
  unsigned sent = visitor_end.sent;
  visitor_end.lose = 1;
  ask(&visitor_told, &visitor, visit, "echo", payload);
  steps(5);
  check(visitor_told.opens == 2 && answered(&visitor_told, payload) && !visitor_end.lose && visitor_end.sent >= sent + 2,
        "a lost frame comes again after a silent poll, through portal_tick, and is answered once");

  unsigned host_closes = host_told.closes, visitor_closes = visitor_told.closes;
  end_link(&host_end, &visitor_end, 1);
  steps(2);
  check(host_told.closes == host_closes + 1 && host_told.closed_with == PORTAL_GONE && !strcmp(host_told.closed_saying, "the link ended") &&
          visitor_told.closes == visitor_closes + 1 && visitor_told.closed_with == PORTAL_GONE &&
          !strcmp(visitor_told.closed_saying, "the link ended"),
        "the link ending: PORTAL_CLOSE with gone and \"%s\", on the host for its open connection and on the visitor for its visit",
        visitor_told.closed_saying);
  bool free_again = !taken(&host) && !taken(&visitor) && !visitor_end.listened;
  uint32_t one = portal_open(&visitor, "lamp", 1), two = portal_open(&visitor, "lamp", 1);
  steps(5);
  check(free_again && one && two && visitor_told.opens == 4 && taken(&host) == 2,
        "after the link ended the places are free again: two new visits fill both places of the host");

  // From here on the host counts its ticks. The visit `one` is the busy one: the frame that acknowledges its last
  // reply, to which the host has nothing to send, arrives again and again.
  counting = api;
  counting.repeat = count;
  setInState(&host, api, &counting);
  uint32_t other = getFromState(&getFromState(&host, connections)[1], handle); // the host's side of the visit `two`
  ask(&visitor_told, &visitor, one, "echo", payload);
  settle();
  host_end.again = visitor_end.last;
  static const struct {
    uint32_t every;
    const char *what;
  } arrivals[] = { { 0, "no frame" }, { 100, "a frame every 100 ms" }, { 900, "a frame every 900 ms" } };
  for (size_t i = 0; i < sizeof arrivals / sizeof *arrivals; i++) {
    now = (uint32_t)-3500; // the clock wraps during the 10 ticks
    host_end.every = arrivals[i].every;
    host_end.at = now + arrivals[i].every;
    host_runs(1);
    uint32_t first = ticked;
    host_runs(10);
    check(ticks == 10 && ticked - first == 10000, "a wait of 1000 ms, and %s: %u ticks in %u ms", arrivals[i].what, ticks,
          (unsigned)(ticked - first));
  }

  host_end.every = 0;
  now += 10000;
  host_runs(1);
  uint32_t late = ticked;
  host_runs(1);
  check(ticked - late == 1000, "after 10 seconds in which the host's loop did not run: one tick, and the next one %u ms later",
        (unsigned)(ticked - late));

  host_end.every = 100;
  host_end.at = now + 100;
  host_runs(1);
  ask(&host_told, &host, other, "name", PORTAL_NONE);
  host_end.lose = 1;
  uint32_t lost = now;
  ether_step(&host_end.base, now, 1000);
  bool waited = host_end.lose || host_end.last_at != lost;
  host_runs(20);
  bool resent = visitor_end.count == 1 && host_end.last_at == ticked && ticked - lost <= 2000;
  visitor_reads();
  ether_step(&host_end.base, now, 1000);
  visitor_reads();
  check(!waited && resent && answered(&host_told, (portal_bytes){ name, sizeof name }),
        "a frame of one visitor arrives every 100 ms, and a call to another is sent before the poll waits, and lost: it is resent at a "
        "tick, %u ms later, and answered",
        (unsigned)(host_end.last_at - lost));

  // A frame with a call of the host is lost. Half a second later, in all rounds but the first, a frame of the visitor arrives:
  // a call, which the host does not accept while its own is not acknowledged. The host sends its call again in the response
  // if its ether can only respond, and otherwise at its next tick.
  static const struct {
    bool arrives, only_responds;
    const char *what;
  } rounds[] = { { false, false, "no frame of the visitor arrives: the call is sent again at a tick, and not before" },
                 { true, false, "a frame of the visitor arrives: the call is sent again at a tick, and not before" },
                 { true, true, "a frame of the visitor arrives, over an ether that can only respond: the call is sent again in the response" } };
  for (size_t i = 0; i < sizeof rounds / sizeof *rounds; i++) {
    host_runs(1);
    sent = host_end.sent;
    host_end.lose = 1, host_end.base.only_responds = rounds[i].only_responds;
    ask(&host_told, &host, other, "name", PORTAL_NONE);
    uint32_t start = now;
    for (int i = 0; i < 1000 && now - start < 500; i++) ether_step(&host_end.base, now, 1000);
    bool right = host_end.sent == sent + 1 && !host_end.lose;
    if (rounds[i].arrives) ask(&visitor_told, &visitor, two, "echo", payload), portal_flush(&visitor);
    ether_step(&host_end.base, now, 1000);
    for (int i = 0; i < 1000 && !visitor_end.count && now - start < 20000; i++) ether_step(&host_end.base, now, 1000);
    right = right && host_end.last_at == (rounds[i].only_responds ? start + 500 : ticked) && host_end.sent == sent + 2;
    for (int read = 0; read < 4; read++) visitor_reads(), ether_step(&host_end.base, now, 1000);
    check(right && answered(&host_told, (portal_bytes){ name, sizeof name }) && (!rounds[i].arrives || answered(&visitor_told, payload)),
          "a frame with a call of the host is lost, and %s", rounds[i].what);
  }
  host_end.base.only_responds = false;

  visitor_end.lose = 1;
  portal_close(&visitor, two); // its ended frame is lost: the host keeps the connection
  host_closes = host_told.closes;
  visitor_closes = visitor_told.closes;
  host_runs(PORTAL_QUIET_TICKS - 1);
  bool full = !enters() && visitor_told.closes == visitor_closes + 1 && visitor_told.closed_with == PORTAL_FAILED && host_told.closes == host_closes;
  host_runs(1);
  bool admitted = enters() && host_told.closes == host_closes + 1 && host_told.closed_with == PORTAL_GONE && taken(&host) == 2;
  check(full && admitted,
        "a visitor disappears from a host with no free place, while a frame of another arrives every 100 ms: a new visitor gets failed "
        "after %d ticks, and is admitted after %d",
        PORTAL_QUIET_TICKS - 1, PORTAL_QUIET_TICKS);
  host_end.every = 0;
  settle();

  told before = host_told;
  ether_on_event(&host_end.base, NULL);
  ask(&visitor_told, &visitor, one, "echo", payload);
  steps(4);
  bool echoes = answered(&visitor_told, payload);
  portal_close(&visitor, one);
  steps(2);
  check(echoes && host_told.opens == before.opens && host_told.closes == before.closes && host_told.calls == before.calls,
        "with no function for events the ether still hands what arrives to the core: the lamp's action answers, and a "
        "leaving is told to nobody");

  calls_without_a_pause();
  check(!dropped, "no more than 16 frames were on their way to one end at a time (%u found no room)", dropped);

  if (failed) printf("%d of the %d checks of the ether in memory are NOT right\n", failed, checks);
  else printf("all %d checks of the ether in memory are right\n", checks);
  return failed ? 1 : 0;
}
