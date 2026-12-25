// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests `observe` through the portals core: the thermostat of the README, defined with PORTAL_SPACE_OBSERVABLE, and a
// device, defined with PORTAL_SPACE_OBSERVABLE_FROM, both exposed with portal_space_actions on one core, and two
// visitors, alice and bob, each with its own core, connected in memory in this program. A visitor records the path
// of each call of `changed`, and replies to it with its own code. Each result prints one line, with whether it is
// what the type specifies. It exits with 1 if any result is not.
#include "try.h"

// ── the observable thermostat of the README ──────────────────────────────────

static int32_t celsius = 18, target = 21, low = 5, high = 30;

// Accepts a target within the limits.
static bool check_target(int32_t degrees) {
  return degrees >= low && degrees <= high;
}

static const portal_space thermostat; // declared here, so that nudge can report a change in it

// Moves the target up by the given number of degrees, and returns the new target.
static portal_space_value nudge(const portal_space_value *inputs) {
  if (inputs[0].number < 0 || inputs[0].number > high - target) return portal_space_error(.reason = "the target would leave the limits");
  target += inputs[0].number;
  portal_space_changed(&thermostat, "target");
  return portal_space_number(target);
}

PORTAL_SPACE_OBSERVABLE(thermostat,
    NUMBER(.key = "celsius", .at = &celsius, .unit = "°C", .description = "the temperature now"),
    NUMBER(.key = "target", .at = &target, .writable = true, .set = check_target, .unit = "°C"),
    OBJECT(.key = "limits", PROPERTIES(NUMBER(.key = "low", .at = &low, .unit = "°C"), NUMBER(.key = "high", .at = &high, .unit = "°C"))),
    FUNCTION(.key = "nudge", .call = nudge, .description = "moves the target up",
             .input = NUMBER(.unit = "°C", .description = "the degrees to move up by"),
             .output = NUMBER(.unit = "°C", .description = "the new target")),
);

// ── a device, from an array of properties, with a path too long for a notification ──

#define LONG_NAME "a_name_so_long_that_the_path_of_a_change_here_does_not_fit_in_a_notification"

static int32_t battery = 80, saved;

static const portal_space_property *const device_properties[] = {
    NUMBER(.key = "battery", .unit = "%", .at = &battery, .writable = true),
    NUMBER(.key = LONG_NAME, .at = &saved, .writable = true),
};
PORTAL_SPACE_OBSERVABLE_FROM(device, device_properties);

// ── the medium: in memory ────────────────────────────────────────────────────

typedef struct {
  uint8_t frames[8][PORTAL_FRAME_SIZE];
  size_t lengths[8];
  int count;
} mailbox;

static void post(mailbox *box, const uint8_t *frame, size_t length) {
  if (box->count == 8) exit(3); // more frames at a time than this test sends
  memcpy(box->frames[box->count], frame, length);
  box->lengths[box->count++] = length;
}

// A visitor: its core, its connections, the frames in transit to it and from it, and what its handler keeps.
typedef struct {
  const char *name;
  uint32_t link; // the link on which the host sends frames to it
  portals_core core;
  mailbox in, out;
  bool slow;               // its frames arrive one iteration of the host's loop later: they wait in `late`
  mailbox late;
  uint32_t visit, device;  // its connections to the thermostat and to the device
  uint32_t hosted;         // the host's handle of its connection to the thermostat
  portal_code replies;     // its reply to `changed`
  bool holds;              // it does not reply to `changed`, and keeps the call in `held`
  portal_ref held;
  uint32_t on, waiting;    // the call whose reply it waits for: its connection and its index
  bool replied;            // and that reply
  portal_code code;
  uint8_t kept[PORTAL_FRAME_SIZE];
  portal_bytes answer;
  int calls;               // the calls of `changed` since the last check, and their paths, one after the other
  uint8_t paths[256];
  size_t length;
} visitor;

static void visitor_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  visitor *v = core->context;
  (void)link;
  post(v->slow ? &v->late : &v->out, frame, length);
}
static uint32_t random32(void) { // good enough for a test, not for a device
  static uint32_t seed = 2463534242u;
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed;
}

static const portal_api visitor_api = { .etherSend = visitor_send, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                        .allow = portal_anyone, .random = random32, PORTAL_CBOR, PORTAL_OPERATIONS };
static visitor alice = { .name = "alice", .link = 1, .core = { .api = &visitor_api, .context = &alice } };
static visitor bob = { .name = "bob", .link = 2, .core = { .api = &visitor_api, .context = &bob } };
static visitor *const visitors[] = { &alice, &bob }; // by link, from 1

static void host_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *from) {
  (void)from;
  post(&visitors[link - 1]->in, frame, length);
}

static const portal_api host_api = { .etherSend = host_send, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                     .allow = portal_anyone, .random = random32, PORTAL_CBOR, PORTAL_OPERATIONS };
static portals_core core = { .api = &host_api };

// The host's handler. The core serves both spaces itself, so a call never comes here. It keeps the handle of the
// connection that opened last, and the reply to a call that the host makes itself.
static uint32_t opened;
static struct {
  uint32_t connection, index; // the host's own call
  bool replied;               // and its reply
  portal_code code;
} own;

static void handle(const portal_event *event) {
  if (event->type == PORTAL_OPEN) opened = event->ref.connection;
  if (event->type == PORTAL_REPLY && event->ref.connection == own.connection && event->ref.index == own.index) {
    own.replied = true;
    own.code = event->code;
  }
  if (event->type == PORTAL_CALL) portal_fail(&core, &event->ref, PORTAL_UNKNOWN, NULL);
}

// A visitor's handler. It keeps the reply to the call it waits for, and the path of each call of `changed`, which
// it replies to with its own code. It has no other action, so it replies to any other call with unknown.
static void hear(visitor *v, const portal_event *event) {
  if (event->type == PORTAL_REPLY && event->ref.connection == v->on && event->ref.index == v->waiting) {
    v->replied = true;
    v->code = event->code;
    v->answer = event->body.at ? (portal_bytes){ v->kept, event->body.length } : PORTAL_NONE;
    if (event->body.length) memcpy(v->kept, event->body.at, event->body.length);
  }
  if (event->type != PORTAL_CALL) return;
  if (!portal_is(event->method, "changed")) {
    portal_fail(&v->core, &event->ref, PORTAL_UNKNOWN, NULL);
    return;
  }
  if (v->length + event->body.length > sizeof v->paths) exit(3); // more paths than this test expects between two checks
  if (event->body.length) memcpy(v->paths + v->length, event->body.at, event->body.length);
  v->length += event->body.length;
  v->calls++;
  if (v->holds) v->held = event->ref;
  else if (v->replies) portal_fail(&v->core, &event->ref, v->replies, NULL);
  else portal_reply(&v->core, &event->ref, PORTAL_NONE);
}

// ── the loops ────────────────────────────────────────────────────────────────

static bool notifying = true; // whether the host's loop calls portal_space_notify

// One iteration of the host's loop: every event to both spaces and to the handler, then the notifications, then
// the frames. Its lines for the thermostat are those of the README.
static void host_loop(void) {
  for (size_t i = 0; i < 2; i++) {
    for (int at = 0; at < visitors[i]->out.count; at++) {
      portal_arrival arrival = portal_arrive(visitors[i]->link, 0, visitors[i]->out.frames[at], visitors[i]->out.lengths[at]);
      portal_event event;
      while (portal_next(&core, &arrival, &event)) {
        portal_space_handle_event(&device, &event);
        portal_space_handle_event(&thermostat, &event);
        handle(&event);
      }
    }
    visitors[i]->out = visitors[i]->late;
    visitors[i]->late.count = 0;
  }
  if (notifying) portal_space_notify(&device, &core);
  if (notifying) portal_space_notify(&thermostat, &core);
  portal_flush(&core);
}

// One iteration of a visitor's loop: every event to its handler, then its frames.
static void visitor_loop(visitor *v) {
  for (int at = 0; at < v->in.count; at++) {
    portal_arrival arrival = portal_arrive(v->link, 0, v->in.frames[at], v->in.lengths[at]);
    for (portal_event event; portal_next(&v->core, &arrival, &event);) hear(v, &event);
  }
  v->in.count = 0;
  portal_flush(&v->core);
}

// Runs the three loops until no frame is in transit.
static void settle(void) {
  for (int round = 0; round < 20; round++) {
    host_loop();
    visitor_loop(&alice);
    visitor_loop(&bob);
    if (!alice.out.count && !bob.out.count) return;
  }
}

// Enters the thermostat from a visitor, and keeps the host's handle of that connection.
static void enter(visitor *v) {
  v->visit = portal_open(&v->core, "thermostat", v->link);
  settle();
  v->hosted = opened;
}

// ── the results ──────────────────────────────────────────────────────────────

static int asked, wrong; // the results, and those that are not as the type specifies

// Records a result that this program checks itself, and prints its line.
static void sure(bool fine, const char *what) {
  asked++;
  wrong += !fine;
  printf("  %s  %s\n", fine ? "ok  " : "FAIL", what);
}

// Makes a call from a visitor on one of its connections, runs the loops until no frame is in transit, and prints
// one line: the call, the reply, and whether that is what the type specifies. `answer` is the expected payload in
// the short notation, or for an error the message, or NULL for none.
static void ask(visitor *v, uint32_t on, const char *action, const char *payload, portal_code code, const char *answer) {
  uint8_t sent[128], expected[128];
  portal_bytes body = made(payload, PORTAL_WRITER(sent));
  portal_bytes right = code ? (answer ? portal_bytes_of(answer) : PORTAL_NONE) : made(answer, PORTAL_WRITER(expected));
  v->replied = false;
  v->on = on;
  v->waiting = portal_call(&v->core, on, action, body);
  settle();
  bool fine = v->replied && v->code == code && v->answer.length == right.length && (!right.length || !memcmp(v->answer.at, right.at, right.length));
  asked++;
  wrong += !fine;
  portal_reader a = portal_reader_of(v->answer);
  printf("  %s  %s: %s", fine ? "ok  " : "FAIL", v->name, action);
  values(body);
  printf("  ->  ");
  if (!v->replied) printf("no reply");
  else if (v->code) printf("%s", codes[v->code]);
  else if (!v->answer.at) printf("nothing");
  else show(&a);
  if (v->replied && v->code && v->answer.length) printf(" \"%.*s\"", (int)v->answer.length, (const char *)v->answer.at);
  printf("\n");
}

// `observe` from a visitor on the thermostat, which starts, or with `stop` stops, observing a path given in the
// short notation. The reply should be ok, with nothing.
static void observe(visitor *v, const char *path, bool stop) {
  char payload[64];
  snprintf(payload, sizeof payload, stop ? "[%s, true]" : "[%s]", path);
  ask(v, v->visit, "observe", payload, PORTAL_OK, NULL);
}

// Checks the calls of `changed` that a visitor received since the last check: how many, and their paths, one after
// the other, in the short notation, or NULL for none. Prints one line, and clears them.
static void heard(visitor *v, int calls, const char *paths) {
  uint8_t expected[256];
  portal_bytes right = made(paths, PORTAL_WRITER(expected));
  bool fine = v->calls == calls && v->length == right.length && (!right.length || !memcmp(v->paths, right.at, right.length));
  asked++;
  wrong += !fine;
  printf("  %s  %s: %d call%s of changed", fine ? "ok  " : "FAIL", v->name, v->calls, v->calls == 1 ? "" : "s");
  values((portal_bytes){ v->paths, v->length });
  printf("\n");
  v->calls = 0;
  v->length = 0;
}

// ── the tests ────────────────────────────────────────────────────────────────

// The payloads of `observe`, and the reply each should get, from alice on the thermostat.
static const struct {
  const char *payload; // in the short notation, or NULL for none
  portal_code code;
} forms[] = {
  { "[['target']]", PORTAL_OK },        // starts
  { "[['target'], true]", PORTAL_OK },  // stops
  { "[['target'], false]", PORTAL_OK }, // starts
  { "[['target'], true]", PORTAL_OK },
  { NULL, PORTAL_UNKNOWN },
  { "['target']", PORTAL_UNKNOWN }, // a path that is not in a list
  { "[['target'], 1]", PORTAL_UNKNOWN },
  { "[['target'], true, 1]", PORTAL_UNKNOWN },
  { "[['limits', 5]]", PORTAL_UNKNOWN }, // a name that is not a string
  { "[['nothing']]", PORTAL_UNKNOWN },
  { "[['limits', 'high', 'more']]", PORTAL_UNKNOWN },
  { "[['nudge']]", PORTAL_DENIED }, // a function has no value
};

int main(void) {
  if (!portal_complete(&host_api) || !portal_complete(&visitor_api)) return 3;
  if (!portal_expose(&core, "thermostat", "a thermostat", portal_space_actions, &thermostat)) return 3;
  if (!portal_expose(&core, "device", "a device", portal_space_actions, &device)) return 3;
  for (size_t i = 0; i < 2; i++) {
    enter(visitors[i]);
    visitors[i]->device = portal_open(&visitors[i]->core, "device", visitors[i]->link);
    settle();
  }

  printf("  the payloads of observe:\n");
  for (size_t i = 0; i < sizeof forms / sizeof *forms; i++) ask(&alice, alice.visit, "observe", forms[i].payload, forms[i].code, NULL);
  uint8_t form[16];
  sure(portal_space_observe(&lamp, 1, made("['on']", PORTAL_WRITER(form)), false) == PORTAL_UNKNOWN,
       "portal_space_observe on the lamp, defined with PORTAL_SPACE  ->  unknown");
  sure(portal_space_observe(&thermostat, 0, made("['nudge']", PORTAL_WRITER(form)), false) == PORTAL_DENIED,
       "portal_space_observe of [\"nudge\"], a function, by the observer 0  ->  denied, which is checked first");
  sure(portal_space_observe(&thermostat, 0, made("['target']", PORTAL_WRITER(form)), false) == PORTAL_FAILED,
       "portal_space_observe of [\"target\"] by the observer 0  ->  failed");

  printf("  alice sends false after the path: for [\"celsius\"], which she does not observe, then for [\"limits\"], which she does:\n");
  ask(&alice, alice.visit, "observe", "[['celsius'], false]", PORTAL_OK, NULL);
  portal_space_changed(&thermostat, "celsius");
  settle();
  heard(&alice, 1, "['celsius']");
  observe(&alice, "['limits']", false);
  ask(&alice, alice.visit, "observe", "[['limits'], false]", PORTAL_OK, NULL);
  portal_space_changed(&thermostat, "limits");
  settle();
  heard(&alice, 1, "['limits']");
  observe(&alice, "['celsius']", true);
  observe(&alice, "['limits']", true);

  printf("  alice observes [\"target\"], and bob the whole space; then sets that succeed, fail, or set the same value:\n");
  observe(&alice, "['target']", false);
  observe(&bob, "[]", false);
  ask(&alice, alice.visit, "set", "[['target'], 25]", PORTAL_OK, NULL);
  heard(&alice, 1, "['target']");
  heard(&bob, 1, "['target']");
  ask(&alice, alice.visit, "set", "[['target'], 40]", PORTAL_FAILED, NULL); // check_target rejects it
  ask(&bob, bob.visit, "set", "[['celsius'], 20]", PORTAL_DENIED, NULL);
  heard(&alice, 0, NULL);
  heard(&bob, 0, NULL);
  ask(&bob, bob.visit, "set", "[['target'], 25]", PORTAL_OK, NULL); // the value it has already
  heard(&alice, 1, "['target']");
  heard(&bob, 1, "['target']");
  observe(&alice, "['target']", true);
  observe(&bob, "[]", true);

  printf("  alice observes [\"limits\"], and bob [\"limits\", \"high\"]; then changes at, above and under them, and elsewhere:\n");
  observe(&alice, "['limits']", false);
  observe(&bob, "['limits', 'high']", false);
  portal_space_changed(&thermostat, "limits", "high");
  settle();
  heard(&alice, 1, "['limits', 'high']");
  heard(&bob, 1, "['limits', 'high']");
  portal_space_changed(&thermostat, "limits");
  settle();
  heard(&alice, 1, "['limits']");
  heard(&bob, 1, "['limits']");
  portal_space_changed(&thermostat, "celsius");
  settle();
  heard(&alice, 0, NULL);
  heard(&bob, 0, NULL);
  observe(&alice, "['limits']", true);
  observe(&bob, "['limits', 'high']", true);

  printf("  alice observes [\"celsius\"], and bob [\"limits\"]; then the application reports changes:\n");
  observe(&alice, "['celsius']", false);
  observe(&bob, "['limits']", false);
  celsius = 19;
  sure(portal_space_changed(&thermostat, "celsius"), "portal_space_changed(&thermostat, \"celsius\")  ->  true");
  settle();
  heard(&alice, 1, "['celsius']");
  heard(&bob, 0, NULL);
  sure(!portal_space_changed(&thermostat, "nothing"), "portal_space_changed(&thermostat, \"nothing\")  ->  false");
  sure(!portal_space_changed(&thermostat, "celsius", "more"), "portal_space_changed(&thermostat, \"celsius\", \"more\")  ->  false");
  sure(!portal_space_changed(&thermostat, "nudge"), "portal_space_changed(&thermostat, \"nudge\"), a function  ->  false");
  settle();
  heard(&alice, 0, NULL);
  heard(&bob, 0, NULL);
  portal_space_changed_at(&thermostat, NULL, 0); // the space itself, the path []
  settle();
  heard(&alice, 1, "[]");
  heard(&bob, 1, "[]");
  sure(portal_space_changed(&lamp, "on") && portal_space_changed_at(&lamp, NULL, 0),
       "portal_space_changed(&lamp, \"on\") and portal_space_changed_at(&lamp, NULL, 0), on a space that cannot be observed  ->  true");
  sure(!portal_space_changed(&lamp, "nothing"), "portal_space_changed(&lamp, \"nothing\")  ->  false");
  observe(&alice, "['celsius']", true);
  observe(&bob, "['limits']", true);

  printf("  bob observes [\"target\"], and alice calls nudge, which reports a change, while the host's loop does not notify:\n");
  observe(&bob, "['target']", false);
  notifying = false;
  ask(&alice, alice.visit, "call", "[['nudge'], 2]", PORTAL_OK, "27");
  heard(&bob, 0, NULL);
  printf("  then the host's loop notifies again:\n");
  notifying = true;
  settle();
  heard(&bob, 1, "['target']");
  observe(&bob, "['target']", true);

  printf("  alice starts observing [\"celsius\"] twice, then stops twice, and stops what she never observed:\n");
  observe(&alice, "['celsius']", false);
  observe(&alice, "['celsius']", false);
  portal_space_changed(&thermostat, "celsius");
  settle();
  heard(&alice, 1, "['celsius']");
  observe(&alice, "['celsius']", true);
  portal_space_changed(&thermostat, "celsius");
  settle();
  heard(&alice, 0, NULL);
  observe(&alice, "['celsius']", true);
  observe(&alice, "['limits']", true);

  printf("  alice and bob observe [\"target\"], then bob stops:\n");
  observe(&alice, "['target']", false);
  observe(&bob, "['target']", false);
  ask(&bob, bob.visit, "set", "[['target'], 22]", PORTAL_OK, NULL);
  heard(&alice, 1, "['target']");
  heard(&bob, 1, "['target']");
  observe(&bob, "['target']", true);
  ask(&alice, alice.visit, "set", "[['target'], 23]", PORTAL_OK, NULL);
  heard(&alice, 1, "['target']");
  heard(&bob, 0, NULL);
  observe(&alice, "['target']", true);

  printf("  alice observes [], [\"limits\"] and [\"limits\", \"high\"], and one change concerns all three:\n");
  observe(&alice, "[]", false);
  observe(&alice, "['limits']", false);
  observe(&alice, "['limits', 'high']", false);
  portal_space_changed(&thermostat, "limits", "high");
  settle();
  heard(&alice, 1, "['limits', 'high']");
  observe(&alice, "[]", true);
  observe(&alice, "['limits']", true);
  observe(&alice, "['limits', 'high']", true);

  printf("  alice observes [\"limits\"], and both limits change before the host's loop runs:\n");
  observe(&alice, "['limits']", false);
  portal_space_changed(&thermostat, "limits", "low");
  portal_space_changed(&thermostat, "limits", "high");
  settle();
  heard(&alice, 1, "['limits']");
  observe(&alice, "['limits']", true);

  printf("  alice observes [], and bob [\"target\"]; then two changes before the host's loop runs:\n");
  observe(&alice, "[]", false);
  observe(&bob, "['target']", false);
  portal_space_changed(&thermostat, "celsius");
  portal_space_changed(&thermostat, "target");
  settle();
  heard(&alice, 1, "[]");
  heard(&bob, 1, "['target']");
  observe(&alice, "[]", true);
  observe(&bob, "['target']", true);

  static const portal_code replies[] = { PORTAL_UNKNOWN, PORTAL_GONE, PORTAL_FAILED };
  printf("  bob observes [\"target\"], and replies ok to changed:\n");
  observe(&bob, "['target']", false);
  for (size_t i = 0; i < sizeof replies / sizeof *replies; i++) {
    bool kept = replies[i] == PORTAL_FAILED; // the observation of a visitor that replies failed stays
    printf("  alice observes [\"target\"] too, and replies %s to changed; then two changes:\n", codes[replies[i]]);
    alice.replies = replies[i];
    observe(&alice, "['target']", false);
    for (int change = 0; change < 2; change++) {
      portal_space_changed(&thermostat, "target");
      settle();
      heard(&alice, change && !kept ? 0 : 1, change && !kept ? NULL : "['target']");
      heard(&bob, 1, "['target']");
    }
    observe(&alice, "['target']", true);
  }
  alice.replies = PORTAL_OK;
  observe(&bob, "['target']", true);

  printf("  alice observes [\"target\"] and is notified once; then the host itself calls an action on her connection:\n");
  observe(&alice, "['target']", false);
  portal_space_changed(&thermostat, "target");
  settle();
  heard(&alice, 1, "['target']");
  own.connection = alice.hosted;
  own.index = portal_call(&core, alice.hosted, "blink", PORTAL_NONE);
  settle();
  sure(own.index && own.replied && own.code == PORTAL_UNKNOWN,
       "the host's call of blink on alice's connection  ->  unknown, a reply to no notification");
  portal_space_changed(&thermostat, "target");
  settle();
  heard(&alice, 1, "['target']");
  observe(&alice, "['target']", true);

  printf("  alice observes [\"celsius\"] and [\"target\"], and replies unknown to changed; then celsius changes, then both:\n");
  observe(&alice, "['celsius']", false);
  observe(&alice, "['target']", false);
  alice.replies = PORTAL_UNKNOWN;
  portal_space_changed(&thermostat, "celsius");
  settle();
  heard(&alice, 1, "['celsius']");
  alice.replies = PORTAL_OK;
  portal_space_changed(&thermostat, "celsius");
  portal_space_changed(&thermostat, "target");
  settle();
  heard(&alice, 1, "['target']");
  observe(&alice, "['celsius']", true);
  observe(&alice, "['target']", true);

  printf("  the table full, then alice closes her connection, while the host's loop does not notify:\n");
  observe(&alice, "['celsius']", false);
  observe(&alice, "['target']", false);
  observe(&bob, "['limits']", false);
  observe(&bob, "[]", false);
  notifying = false;
  portal_close(&alice.core, alice.visit);
  settle();
  ask(&bob, bob.visit, "observe", "[['limits', 'low']]", PORTAL_FAILED, "too many observations");
  printf("  then the host's loop notifies again:\n");
  notifying = true;
  settle();
  ask(&bob, bob.visit, "observe", "[['limits', 'low']]", PORTAL_OK, NULL);
  printf("  alice enters again, and the table is full; then the host ends bob's connection, while its loop does not notify:\n");
  enter(&alice);
  observe(&alice, "['celsius']", false);
  notifying = false;
  portal_close(&core, bob.hosted);
  settle();
  ask(&alice, alice.visit, "observe", "[['target']]", PORTAL_FAILED, "too many observations");
  printf("  then the host's loop notifies again:\n");
  notifying = true;
  settle();
  ask(&alice, alice.visit, "observe", "[['target']]", PORTAL_OK, NULL);
  enter(&bob);
  observe(&alice, "['celsius']", true);
  observe(&alice, "['target']", true);

  printf("  a full table, then a stop:\n");
  observe(&alice, "['celsius']", false);
  observe(&alice, "['target']", false);
  observe(&bob, "['limits']", false);
  observe(&bob, "[]", false);
  ask(&bob, bob.visit, "observe", "[['limits', 'low']]", PORTAL_FAILED, "too many observations");
  observe(&alice, "['celsius']", true);
  ask(&bob, bob.visit, "observe", "[['limits', 'low']]", PORTAL_OK, NULL);
  observe(&alice, "['target']", true);
  observe(&bob, "['limits']", true);
  observe(&bob, "[]", true);
  observe(&bob, "['limits', 'low']", true);

  printf("  alice observes [\"target\"], the host fills its queue to alice with its own calls, and the target changes:\n");
  observe(&alice, "['target']", false);
  portal_connection *to_alice = NULL;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++)
    if (getFromState(&getFromState(&core, connections)[i], handle) == alice.hosted) to_alice = &getFromState(&core, connections)[i];
  int fills = 0;
  while (portal_call(&core, alice.hosted, "fill", PORTAL_NONE)) fills++;
  uint16_t queued = to_alice ? getFromState(to_alice, count) : 0;
  portal_space_changed(&thermostat, "target");
  portal_space_notify(&thermostat, &core);
  bool waits = false;
  for (size_t i = 0; i < PORTAL_SPACE_MAX_OBSERVATIONS; i++) waits = waits || thermostat.observations->list[i].changed;
  sure(fills && to_alice && getFromState(to_alice, count) == queued && waits,
       "with the queue to alice full, portal_space_notify queues nothing, and the change waits");
  settle();
  heard(&alice, 1, "['target']");
  observe(&alice, "['target']", true);

  printf("  alice observes [\"celsius\"] and [\"target\"], and bob [\"celsius\"]; celsius changes, and alice does not reply to changed yet:\n");
  observe(&alice, "['celsius']", false);
  observe(&alice, "['target']", false);
  observe(&bob, "['celsius']", false);
  alice.holds = true;
  portal_space_changed(&thermostat, "celsius");
  settle();
  heard(&alice, 1, "['celsius']");
  heard(&bob, 1, "['celsius']");
  printf("  then both values change, celsius twice, and she replies after that:\n");
  static const char *const places[] = { "celsius", "target", "celsius" };
  for (size_t i = 0; i < sizeof places / sizeof *places; i++) {
    portal_space_changed(&thermostat, places[i]);
    settle();
  }
  heard(&alice, 0, NULL);
  heard(&bob, 2, "['celsius'] ['celsius']");
  portal_reply(&alice.core, &alice.held, PORTAL_NONE);
  settle();
  heard(&alice, 1, "[]");
  printf("  then only the target changes, twice, before she replies again:\n");
  portal_space_changed(&thermostat, "target");
  portal_space_changed(&thermostat, "target");
  settle();
  heard(&alice, 0, NULL);
  alice.holds = false;
  portal_reply(&alice.core, &alice.held, PORTAL_NONE);
  settle();
  heard(&alice, 1, "['target']");
  observe(&alice, "['target']", true);
  observe(&bob, "['celsius']", true);

  // The host accepts a call only while none of its own entries is unacknowledged. Alice's frames are late, so with a
  // notification for every change, the latest one would be unacknowledged whenever a frame of hers arrives.
  printf("  celsius changes in every iteration of the host's loop, alice's frames arrive one iteration late, and she calls get 20 times:\n");
  int longest = 0;
  alice.slow = true;
  for (int call = 0; call < 20; call++) {
    int iterations = 0;
    alice.replied = false;
    alice.on = alice.visit;
    alice.waiting = portal_call(&alice.core, alice.visit, "get", made("['celsius']", PORTAL_WRITER(form)));
    portal_flush(&alice.core);
    for (; !alice.replied && iterations < 100; iterations++) {
      portal_space_changed(&thermostat, "celsius");
      host_loop();
      visitor_loop(&alice);
      alice.calls = 0;
      alice.length = 0;
    }
    if (iterations > longest) longest = iterations;
  }
  sure(alice.replied && !alice.code && longest <= 4, "each get is replied to within 4 iterations");
  alice.slow = false;
  settle();
  observe(&alice, "['celsius']", true);

  printf("  alice observes a path too long for a notification, on the device, and bob sets it:\n");
  ask(&alice, alice.device, "observe", "[['" LONG_NAME "']]", PORTAL_OK, NULL);
  ask(&bob, bob.device, "set", "[['" LONG_NAME "'], 5]", PORTAL_OK, NULL);
  heard(&alice, 1, "[]");
  ask(&alice, alice.device, "observe", "[['" LONG_NAME "'], true]", PORTAL_OK, NULL);

  printf("  alice observes [\"target\"], and bob the whole space, while the host's loop does not notify, and nothing changes:\n");
  notifying = false;
  observe(&alice, "['target']", false);
  observe(&bob, "[]", false);
  portal_space_notify(&thermostat, &core);
  portal_space_notify(&device, &core);
  portal_flush(&core);
  sure(!alice.in.count && !bob.in.count, "portal_space_notify with no change recorded, then portal_flush  ->  the host sends no frame");
  notifying = true;
  observe(&alice, "['target']", true);
  observe(&bob, "[]", true);

  printf("  bob observes [\"battery\"] on the device, made with PORTAL_SPACE_OBSERVABLE_FROM:\n");
  ask(&bob, bob.device, "observe", "[['battery']]", PORTAL_OK, NULL);
  ask(&alice, alice.device, "set", "[['battery'], 75]", PORTAL_OK, NULL);
  heard(&alice, 0, NULL);
  heard(&bob, 1, "['battery']");
  battery = 70;
  sure(portal_space_changed(&device, "battery"), "portal_space_changed(&device, \"battery\")  ->  true");
  settle();
  heard(&bob, 1, "['battery']");
  ask(&bob, bob.device, "observe", "[['battery'], true]", PORTAL_OK, NULL);

  if (wrong) printf("%d of the %d results are NOT as the type specifies\n", wrong, asked);
  else printf("all %d results are as the type specifies\n", asked);
  return wrong ? 1 : 0;
}
