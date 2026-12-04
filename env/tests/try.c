// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tries the env through the portals core: the lamp and the freezer of try.h, each exposed with
// portal_env_actions, both on one core, and a visitor with a core of its own, joined in memory in this program.
// Each exchange is one line: what the visitor asked, what came back, and whether that is what the type says. It
// ends with 1 when one is not.
#include "try.h"

// ── the medium: in memory ────────────────────────────────────────────────────

typedef struct {
  uint8_t frames[8][PORTAL_FRAME_SIZE];
  size_t lengths[8];
  int count;
} mailbox;
static mailbox to_lamp, to_visitor;

static void post(mailbox *box, const uint8_t *frame, size_t length) {
  if (box->count == 8) return; // more than one call at a time would need more
  memcpy(box->frames[box->count], frame, length);
  box->lengths[box->count++] = length;
}
static void lamp_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  (void)link, (void)core;
  post(&to_visitor, frame, length);
}
static void visitor_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  (void)link, (void)core;
  post(&to_lamp, frame, length);
}
static uint32_t random32(void) { // enough for a try, not for a device
  static uint32_t seed = 2463534242u;
  seed ^= seed << 13;
  seed ^= seed >> 17;
  seed ^= seed << 5;
  return seed;
}

static const portal_api lamp_api = { .etherSend = lamp_send, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                     .allow = portal_anyone, .random = random32, PORTAL_CBOR, PORTAL_OPERATIONS };
static const portal_api visitor_api = { .etherSend = visitor_send, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                        .allow = portal_anyone, .random = random32, PORTAL_CBOR, PORTAL_OPERATIONS };
static portals_core host = { .api = &lamp_api }, visitor = { .api = &visitor_api };

// The host's handler. The core answers the lamp and the freezer itself: a call comes here only into a name exposed
// with no actions, and it is unknown.
static void serve(const portal_event *event) {
  if (event->type == PORTAL_CALL) portal_fail(&host, &event->ref, PORTAL_UNKNOWN, NULL);
}

// The visitor's: the reply to the call it waits for, kept.
static uint32_t visit, waiting;
static bool replied;
static portal_code code;
static uint8_t kept[PORTAL_FRAME_SIZE];
static portal_bytes answer;

static void hear(const portal_event *event) {
  if (event->type != PORTAL_REPLY || event->ref.connection != visit || event->ref.index != waiting) return;
  replied = true;
  code = event->code;
  answer = event->body.at ? (portal_bytes){ kept, event->body.length } : PORTAL_NONE;
  if (event->body.length) memcpy(kept, event->body.at, event->body.length);
}

static void deliver(mailbox *box, portals_core *to, void (*handle)(const portal_event *)) {
  for (int i = 0; i < box->count; i++) {
    portal_arrival arrival = portal_arrive(1, 0, box->frames[i], box->lengths[i]);
    for (portal_event event; portal_next(to, &arrival, &event);) handle(&event);
  }
  box->count = 0;
}

// Carries frames both ways until neither side has anything to say.
static void settle(void) {
  for (int round = 0; round < 20; round++) {
    portal_flush(&host);
    portal_flush(&visitor);
    if (!to_lamp.count && !to_visitor.count) return;
    deliver(&to_lamp, &host, serve);
    deliver(&to_visitor, &visitor, hear);
  }
}

// ── the exchanges ────────────────────────────────────────────────────────────

typedef struct {
  const char *action, *payload; // the payload in the short form. NULL: none
  portal_code code;             // how the reply should end
  const char *answer;           // what it should bring: a payload in the short form, or with an error the message. NULL: nothing
} exchange;

static const char about[] = "{'id': 'lamp', 'description': 'a lamp', 'type': 'env', 'actions': {}}";
static const char misfit[] = "the payload is not what it takes"; // what the library says to a payload of another shape

static const exchange exchanges[] = {
  { "@describe", NULL, PORTAL_OK, about },
  { "schema", NULL, PORTAL_OK, schema },
  { "get", "[]", PORTAL_OK, "{'on': true, 'model': 'A19', 'color': {'hue': 30}}" },
  { "get", "['model']", PORTAL_OK, "'A19'" },
  { "get", "['color', 'hue']", PORTAL_OK, "30" },
  { "get", "['color']", PORTAL_OK, "{'hue': 30}" },
  { "set", "[['color', 'hue'], 200]", PORTAL_OK, NULL },
  { "get", "['color', 'hue']", PORTAL_OK, "200" },
  { "set", "[['on'], false]", PORTAL_OK, NULL },
  { "get", "[]", PORTAL_OK, "{'on': false, 'model': 'A19', 'color': {'hue': 200}}" },
  { "call", "[['color', 'spin'], 90]", PORTAL_OK, "290" },
  { "call", "[['color', 'spin']]", PORTAL_FAILED, misfit },
  { "call", "[['color', 'spin'], -90]", PORTAL_FAILED, "it takes a whole number of degrees" }, // the lamp's own refusal
  // what is not there, or cannot be done there
  { "get", "['nothing']", PORTAL_UNKNOWN, NULL },
  { "get", "['colo']", PORTAL_UNKNOWN, NULL }, // a name is compared whole
  { "get", "['model', 'size']", PORTAL_UNKNOWN, NULL },
  { "get", "['color', 'spin']", PORTAL_DENIED, NULL },
  { "set", "[['nothing'], 1]", PORTAL_UNKNOWN, NULL },
  { "set", "[['model'], 'E27']", PORTAL_DENIED, NULL },
  { "set", "[['color'], 1]", PORTAL_DENIED, NULL },
  { "set", "[[], 1]", PORTAL_DENIED, NULL },
  { "set", "[['color', 'spin'], 1]", PORTAL_DENIED, NULL },
  { "set", "[['color', 'hue'], 400]", PORTAL_FAILED, NULL },
  { "set", "[['on'], 1]", PORTAL_FAILED, NULL },
  { "call", "[['nothing']]", PORTAL_UNKNOWN, NULL },
  { "call", "[['color', 'hue'], 1]", PORTAL_DENIED, NULL },
  // payloads of another form
  { "get", NULL, PORTAL_UNKNOWN, NULL },
  { "get", "'model'", PORTAL_UNKNOWN, NULL },
  { "get", "['color', 5]", PORTAL_UNKNOWN, NULL },
  { "get", "{'path': ['model']}", PORTAL_UNKNOWN, NULL },
  { "set", NULL, PORTAL_UNKNOWN, NULL },
  { "set", "[['on']]", PORTAL_UNKNOWN, NULL },
  { "set", "['on', true]", PORTAL_UNKNOWN, NULL },
  { "set", "[['on'], true, 1]", PORTAL_UNKNOWN, NULL },
  { "call", NULL, PORTAL_UNKNOWN, NULL },
  { "call", "['color', 'spin']", PORTAL_UNKNOWN, NULL },
  { "call", "[['color', 'spin'], 1, 2]", PORTAL_UNKNOWN, NULL },
  { "schema", "'anything'", PORTAL_OK, schema }, // a payload is not read
  { "nothing", NULL, PORTAL_UNKNOWN, NULL },     // not an action of the lamp
};

// What the core describes the freezer with, as the map a hand would pack.
static const char freezer_about[] = "{'id': 'freezer', 'description': 'a freezer', 'type': 'env', 'actions': {}}";

static const exchange freezing[] = {
  { "@describe", NULL, PORTAL_OK, freezer_about },
  { "schema", NULL, PORTAL_OK, freezer_schema },
  { "get", "[]", PORTAL_OK, "{'celsius': -18, 'label': 'peas'}" },
  { "set", "[['celsius'], -25]", PORTAL_OK, NULL },
  { "get", "['celsius']", PORTAL_OK, "-25" },
  { "set", "[['celsius'], 2147483648]", PORTAL_FAILED, NULL },
  { "call", "[['stock'], {'label': 'cod', 'celsius': -21}]", PORTAL_OK, "-21" },
  { "call", "[['stock'], {'label': 'cod'}]", PORTAL_FAILED, misfit },
  { "call", "[['defrost'], 5]", PORTAL_OK, NULL },
  { "get", "[]", PORTAL_OK, "{'celsius': 4, 'label': 'cod'}" },
  { "blink", NULL, PORTAL_UNKNOWN, NULL }, // not an action of the freezer
};

// Envs that are not exposed: a row with no key, a function with no `.call` below an object, a row that says
// `.writable` with nowhere for the value to go, and a text with `.at` and no `.size`.
PORTAL_ENV(keyless, NUMBER(.value = 30), BOOLEAN(.key = "on"));
PORTAL_ENV(uncalled, OBJECT(.key = "lights", ROWS(FUNCTION(.key = "blink"))));
PORTAL_ENV(nowhere, NUMBER(.key = "count", .writable = true));
PORTAL_ENV(unsized, STRING(.key = "label", .at = label));

static const struct {
  const portal_env *env;
  const char *id, *what;
} refused[] = { { &keyless, "keyless", "a row with no key" },
                { &uncalled, "uncalled", "a function with no .call, below an object" },
                { &nowhere, "nowhere", "a row that says .writable, with nowhere for the value to go" },
                { &unsized, "unsized", "a text with .at and no .size" } };

static int asked, wrong; // the lines that ran, and those that are not as the type says

// Makes the call the exchange says on `connection`, and prints one line.
static void call_on(uint32_t connection, const exchange *x) {
  uint8_t sent[64], expected[512];
  portal_bytes payload = made(x->payload, PORTAL_WRITER(sent));
  portal_bytes right = x->code ? (x->answer ? portal_bytes_of(x->answer) : PORTAL_NONE) : made(x->answer, PORTAL_WRITER(expected));
  replied = false;
  visit = connection;
  waiting = portal_call(&visitor, visit, x->action, payload);
  settle();
  bool fine = replied && code == x->code && answer.length == right.length && (!right.length || !memcmp(answer.at, right.at, right.length));
  asked++;
  wrong += !fine;
  portal_reader a = portal_reader_of(answer);
  printf("  %s  %s", fine ? "ok  " : "FAIL", x->action);
  values(payload);
  printf("  ->  ");
  if (!replied) printf("no reply");
  else if (code) printf("%s", codes[code]);
  else if (!answer.at) printf("nothing");
  else show(&a);
  if (replied && code && answer.length) printf(" \"%.*s\"", (int)answer.length, (const char *)answer.at);
  printf("\n");
}

int main(void) {
  if (!portal_complete(&lamp_api) || !portal_complete(&visitor_api)) return 3;
  // While every place in the core is free, the envs that cannot be answered are not exposed.
  for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
    bool exposed = portal_expose(&host, refused[i].id, "refused", portal_env_actions, refused[i].env);
    asked++;
    wrong += exposed;
    printf("  %s  portal_expose \"%s\", %s  ->  %s\n", exposed ? "FAIL" : "ok  ", refused[i].id, refused[i].what,
           exposed ? "true" : "false");
  }
  portal_expose(&host, "lamp", "a lamp", portal_env_actions, &lamp);
  portal_expose(&host, "freezer", "a freezer", portal_env_actions, &freezer);
  uint32_t lamp_visit = portal_enter(&visitor, "lamp", 1), freezer_visit = portal_enter(&visitor, "freezer", 1);
  for (size_t i = 0; i < sizeof exchanges / sizeof *exchanges; i++) call_on(lamp_visit, &exchanges[i]);
  for (size_t i = 0; i < sizeof freezing / sizeof *freezing; i++) call_on(freezer_visit, &freezing[i]);
  // A name exposed with no actions, in the place of the freezer once it is taken back, is not answered as the freezer.
  portal_unexpose(&host, "freezer");
  portal_expose(&host, "plain", "a plain one", PORTAL_NO_ACTIONS, NULL);
  printf("  the freezer taken back, and \"plain\" exposed in its place:\n");
  call_on(portal_enter(&visitor, "plain", 1), &(const exchange){ "schema", NULL, PORTAL_UNKNOWN, NULL });
  if (wrong) printf("%d of the %d answers are NOT as the type says\n", wrong, asked);
  else printf("all %d answers are as the type says\n", asked);
  return wrong ? 1 : 0;
}
