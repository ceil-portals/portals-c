// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests spaces on their own: the four functions of portals_space.h called on the lamp and the freezer of try.h and
// on the spaces below, whose values are stored in this program's own variables, in a program that has nothing of
// the portals core except its reader and writer. Each call prints one line: the request, the result, and whether
// that is what the type specifies. It exits with 1 if any result is not.
#include "try.h"

static int sets; // how many times a `.set` of the spaces below ran

// ── a function whose `.input` declares more than the schema contains ─────────
// The key of the input, and the `.writable` and `.set` of its property, are not read. As an object, the input lists its
// properties by their keys.
PORTAL_SPACE(palette,
    FUNCTION(.key = "mix", .call = spin,
             .input = OBJECT(.key = "unread", PROPERTIES(NUMBER(.key = "red", .unit = "%", .writable = true, .set = check_hue)))));

// ── a light: a boolean written to its variable after its `.set`, and a string returned unchanged ──

static bool pin; // the LED's pin, which set_led sets
static bool led; // the value of the property "led"

static bool set_led(bool on) {
  sets++;
  pin = on;
  return true;
}
static portal_space_value echo(const portal_space_value *inputs) { return inputs[0]; }

PORTAL_SPACE(light,
    BOOLEAN(.key = "led", .at = &led, .writable = true, .set = set_led, .description = "the built-in LED: true is on"),
    FUNCTION(.key = "echo", .call = echo, .description = "returns the text unchanged",
             .input = STRING(.description = "any text"), .output = STRING(.description = "any text")),
);

// ── a blinker: values in variables, fixed ones, and one computed on each read ──

static int32_t uptime; // in seconds, one more each time it is read
static int32_t period = 500, high = 30;

static int32_t get_uptime(void) { return ++uptime; }

PORTAL_SPACE(blinker,
    STRING(.key = "firmware", .value = "1.0.2"),                             // a fixed string: no callback at all
    NUMBER(.key = "period", .at = &period, .writable = true, .unit = "ms"),  // in its variable, and the visitor may set it
    NUMBER(.key = "uptime", .get = get_uptime, .unit = "s"),                 // only the device knows it: read each time
    OBJECT(.key = "limits", PROPERTIES(NUMBER(.key = "low", .value = 5), NUMBER(.key = "high", .at = &high))),
);

// ── what can be set: the three defaults, and each case of the rule ──────────

static int32_t level = 3; // a variable of the test, read through `.get`
static int32_t count, kept = 2;
static bool lit;

// Rejects a number below 1.
static bool positive(int32_t number) {
  sets++;
  return number > 0;
}
static int32_t get_level(void) { return level; }
static bool set_level(int32_t number) {
  sets++;
  level = number;
  return true;
}
// Rejects the empty string.
static bool send(const char *text, size_t length) {
  sets++;
  (void)text;
  return length > 0;
}
static bool hush(bool on) {
  sets++;
  return on;
}

PORTAL_SPACE(rules,
    NUMBER(.key = "count", .at = &count), BOOLEAN(.key = "lit", .at = &lit),     // 0 and false, as their variables start
    STRING(.key = "note"),                                                        // with no `.value`
    NUMBER(.key = "kept", .at = &kept, .writable = true, .set = positive),        // written to its variable, after its `.set`
    NUMBER(.key = "asked", .writable = true, .get = get_level, .set = set_level), // passed to its `.set`
    NUMBER(.key = "shown", .writable = true, .get = get_level),                   // nowhere to store it
    STRING(.key = "fixed", .value = "x", .writable = true),                       // a string with no `.set`
    STRING(.key = "sent", .value = "y", .writable = true, .set = send),           // passed to its `.set`
    BOOLEAN(.key = "quiet", .set = hush),                                         // not writable
);

// ── what a function returns: each value macro, and the errors ───────────────

static portal_space_value minus_seven(const portal_space_value *inputs) {
  (void)inputs;
  return portal_space_number(-7);
}
static portal_space_value done(const portal_space_value *inputs) {
  (void)inputs;
  return portal_space_text("done");
}
static portal_space_value yes(const portal_space_value *inputs) {
  (void)inputs;
  return portal_space_boolean(true);
}
static portal_space_value nothing(const portal_space_value *inputs) {
  (void)inputs;
  return portal_space_none;
}
// Fails in the way its number selects: with a reason, with a code and a reason, with the last code it may return,
// with no message, and with PORTAL_OK and 6, codes it may not return.
static portal_space_value fail(const portal_space_value *inputs) {
  if (inputs->number == 0) return portal_space_error(.reason = "the motor is busy");
  if (inputs->number == 1) return portal_space_error(.code = PORTAL_DENIED, .reason = "locked by the owner");
  if (inputs->number == 2) return portal_space_error(.code = PORTAL_TIMEOUT);
  if (inputs->number == 3) return portal_space_error();
  if (inputs->number == 4) return portal_space_error(.code = PORTAL_OK, .reason = "all is well");
  return portal_space_error(.code = 6, .reason = "past the last code");
}

PORTAL_SPACE(makers,
    FUNCTION(.key = "number", .call = minus_seven, .output = NUMBER()),
    FUNCTION(.key = "text", .call = done, .output = STRING()),
    FUNCTION(.key = "boolean", .call = yes, .output = BOOLEAN()),
    FUNCTION(.key = "nothing", .call = nothing),
    FUNCTION(.key = "unread", .call = minus_seven), // with no `.output`, its return value is ignored
    FUNCTION(.key = "fail", .call = fail, .input = NUMBER(), .output = NUMBER()),
);

// ── inputs: as many values as a function accepts, and one more ──────────────

// Returns the last of the values that a function accepts.
static portal_space_value last(const portal_space_value *inputs) { return inputs[PORTAL_SPACE_MAX_INPUTS - 1]; }

static const portal_space_property *const digits[] = {
    NUMBER(.key = "1"), NUMBER(.key = "2"), NUMBER(.key = "3"), NUMBER(.key = "4"), NUMBER(.key = "5"),
    NUMBER(.key = "6"), NUMBER(.key = "7"), NUMBER(.key = "8"), NUMBER(.key = "9"),
};
PORTAL_SPACE(eight, FUNCTION(.key = "last", .call = last, .input = OBJECT(.children = digits, .count = 8), .output = NUMBER()));
PORTAL_SPACE(nine, FUNCTION(.key = "last", .call = last, .input = OBJECT(.children = digits, .count = 9), .output = NUMBER()));

// ── units: the unit of measurement of a number, and the kind of a string ──────

PORTAL_SPACE(paint,
    NUMBER(.key = "width", .value = 3, .unit = "mm"),
    STRING(.key = "color", .value = "#ff8000", .unit = "color"),
);

// Properties that must not compile. `make test` builds this file with -DREFUSE=1, 2 and 3, and the compiler must stop
// at the field each one names: a function has no `.writable`, a number has no `.call`, and the parameter of a number's
// `.set` is an int32_t.
#if REFUSE == 1
PORTAL_SPACE(refused, FUNCTION(.key = "f", .call = nothing, .writable = true));
#elif REFUSE == 2
PORTAL_SPACE(refused, NUMBER(.key = "n", .call = nothing));
#elif REFUSE == 3
PORTAL_SPACE(refused, NUMBER(.key = "n", .writable = true, .set = set_led));
#endif

// ── the test cases ───────────────────────────────────────────────────────────

typedef struct {
  const char *action;       // "schema", "get", "set" or "call"
  const char *path, *given; // in the short notation: the path, and the value or the payload, or NULL for none
  portal_code code;         // the code it should return
  const char *answer;       // what it should write, in the short notation, or NULL for nothing
} check;

static const char misfit[] = "'the payload does not match the expected type'"; // the library's reply to a payload of another shape

static const check checks[] = {
  { "schema", NULL, NULL, PORTAL_OK, schema },
  { "get", "[]", NULL, PORTAL_OK, "{'on': true, 'model': 'A19', 'color': {'hue': 30}}" },
  { "get", "['model']", NULL, PORTAL_OK, "'A19'" },
  { "get", "['color', 'hue']", NULL, PORTAL_OK, "30" },
  { "get", "['color']", NULL, PORTAL_OK, "{'hue': 30}" },
  { "set", "['color', 'hue']", "200", PORTAL_OK, NULL },
  { "get", "['color', 'hue']", NULL, PORTAL_OK, "200" },
  { "call", "['color', 'spin']", "90", PORTAL_OK, "290" },
  { "call", "['color', 'spin']", NULL, PORTAL_FAILED, misfit },
  { "call", "['color', 'spin']", "'90'", PORTAL_FAILED, misfit },
  { "call", "['color', 'spin']", "-90", PORTAL_FAILED, "'the degrees must not be negative'" }, // the lamp's own error
  // a path with no property, or an operation that the property does not support
  { "get", "['nothing']", NULL, PORTAL_UNKNOWN, NULL },
  { "get", "['colo']", NULL, PORTAL_UNKNOWN, NULL }, // a name is compared in full
  { "get", "['model', 'size']", NULL, PORTAL_UNKNOWN, NULL },
  { "get", "['color', 'spin']", NULL, PORTAL_DENIED, NULL },
  { "set", "['nothing']", "1", PORTAL_UNKNOWN, NULL },
  { "set", "['model']", "'E27'", PORTAL_DENIED, NULL },
  { "set", "['color']", "1", PORTAL_DENIED, NULL },
  { "set", "[]", "1", PORTAL_DENIED, NULL },
  { "set", "['color', 'spin']", "1", PORTAL_DENIED, NULL },
  { "set", "['color', 'hue']", "400", PORTAL_FAILED, NULL },
  { "set", "['color', 'hue']", "-1", PORTAL_FAILED, NULL },
  { "set", "['on']", "1", PORTAL_FAILED, NULL },
  { "call", "['nothing']", NULL, PORTAL_UNKNOWN, NULL },
  { "call", "['color', 'hue']", "1", PORTAL_DENIED, NULL },
  { "call", "[]", NULL, PORTAL_DENIED, NULL },
  // a path that is not a list of strings with nothing after it
  { "get", NULL, NULL, PORTAL_UNKNOWN, NULL },
  { "get", "'model'", NULL, PORTAL_UNKNOWN, NULL },
  { "get", "['color', 5]", NULL, PORTAL_UNKNOWN, NULL },
  { "get", "['model'] 1", NULL, PORTAL_UNKNOWN, NULL },
  { "set", "['on'] ['on']", "true", PORTAL_UNKNOWN, NULL },
  { "call", "{'path': ['color', 'spin']}", "1", PORTAL_UNKNOWN, NULL },
};

static const check freezing[] = {
  { "schema", NULL, NULL, PORTAL_OK, freezer_schema },
  { "get", "[]", NULL, PORTAL_OK, "{'celsius': -18, 'label': 'peas'}" },
  // a negative number, both ends of int32_t, and beyond them a number that is rejected
  { "set", "['celsius']", "-25", PORTAL_OK, NULL },
  { "get", "['celsius']", NULL, PORTAL_OK, "-25" },
  { "set", "['celsius']", "2147483647", PORTAL_OK, NULL },
  { "get", "['celsius']", NULL, PORTAL_OK, "2147483647" },
  { "set", "['celsius']", "-2147483648", PORTAL_OK, NULL },
  { "get", "['celsius']", NULL, PORTAL_OK, "-2147483648" },
  { "set", "['celsius']", "2147483648", PORTAL_FAILED, NULL },
  { "set", "['celsius']", "-2147483649", PORTAL_FAILED, NULL },
  { "set", "['celsius']", "'cold'", PORTAL_FAILED, NULL },
  // a string, set and read back
  { "set", "['label']", "'ice'", PORTAL_OK, NULL },
  { "get", "['label']", NULL, PORTAL_OK, "'ice'" },
  { "set", "['label']", "'too long'", PORTAL_FAILED, NULL }, // 8 bytes do not fit in 8 chars with the terminating zero
  { "set", "['label']", "1", PORTAL_FAILED, NULL },
  // a function whose input is an object: its two values arrive in the order of the properties
  { "call", "['stock']", "{'celsius': -20, 'label': 'fish'}", PORTAL_OK, "-20" },
  { "get", "[]", NULL, PORTAL_OK, "{'celsius': -20, 'label': 'fish'}" },
  { "call", "['stock']", "{'label': 'cod', 'celsius': -21}", PORTAL_OK, "-21" },
  { "get", "[]", NULL, PORTAL_OK, "{'celsius': -21, 'label': 'cod'}" },
  { "call", "['stock']", "{'celsius': 1, 'label': 'too long'}", PORTAL_FAILED, "'the label is too long'" },
  // and payloads it does not accept, for which it is not run: nothing changes
  { "call", "['stock']", "{'celsius': 1}", PORTAL_FAILED, misfit },                         // a name missing
  { "call", "['stock']", "{'celsius': 1, 'celsius': 2}", PORTAL_FAILED, misfit },           // a name twice
  { "call", "['stock']", "{'celsius': 1, 'label': 'x', 'more': 2}", PORTAL_FAILED, misfit }, // one name too many
  { "call", "['stock']", "{'celsius': 1, 'name': 'x'}", PORTAL_FAILED, misfit },            // another name
  { "call", "['stock']", "{'celsius': '1', 'label': 'x'}", PORTAL_FAILED, misfit },         // a wrong type
  { "call", "['stock']", "{'celsius': 2147483648, 'label': 'x'}", PORTAL_FAILED, misfit },  // a number past int32_t
  { "call", "['stock']", "[1, 'x']", PORTAL_FAILED, misfit },
  { "call", "['stock']", NULL, PORTAL_FAILED, misfit },
  { "get", "[]", NULL, PORTAL_OK, "{'celsius': -21, 'label': 'cod'}" },
  // a function with no input, called with a payload
  { "call", "['defrost']", "5", PORTAL_OK, NULL },
  { "get", "['celsius']", NULL, PORTAL_OK, "4" },
};

static const check unlit[] = {
  { "schema", NULL, NULL, PORTAL_OK,
    "{'type': 'object', 'children': [{'key': 'led', 'type': 'boolean', 'meta': {'description': 'the built-in LED: true is on', "
    "'writable': true}}, {'key': 'echo', 'type': 'function', 'meta': {'description': 'returns the text unchanged', 'input': "
    "{'type': 'string', 'meta': {'description': 'any text'}}, 'output': {'type': 'string', 'meta': {'description': 'any text'}}}}]}" },
  { "get", "[]", NULL, PORTAL_OK, "{'led': false}" },
};

static const check lighting[] = {
  { "set", "['led']", "true", PORTAL_OK, NULL },
  { "get", "['led']", NULL, PORTAL_OK, "true" },
  { "set", "['led']", "1", PORTAL_FAILED, NULL },
  { "call", "['echo']", "'hello'", PORTAL_OK, "'hello'" },
  { "call", "['echo']", "5", PORTAL_FAILED, misfit },
};

static const check blinking[] = {
  { "schema", NULL, NULL, PORTAL_OK,
    "{'type': 'object', 'children': [{'key': 'firmware', 'type': 'string'}, {'key': 'period', 'type': 'number', 'meta': {'unit': "
    "'ms', 'writable': true}}, {'key': 'uptime', 'type': 'number', 'meta': {'unit': 's'}}, {'key': 'limits', 'type': 'object', "
    "'children': [{'key': 'low', 'type': 'number'}, {'key': 'high', 'type': 'number'}]}]}" },
  { "get", "[]", NULL, PORTAL_OK, "{'firmware': '1.0.2', 'period': 500, 'uptime': 1, 'limits': {'low': 5, 'high': 28}}" },
  { "get", "['uptime']", NULL, PORTAL_OK, "2" }, // read again
  { "set", "['period']", "250", PORTAL_OK, NULL },
  { "get", "['period']", NULL, PORTAL_OK, "250" },
  { "set", "['uptime']", "1", PORTAL_DENIED, NULL },
  { "set", "['firmware']", "'1.0.3'", PORTAL_DENIED, NULL },
  { "set", "['limits', 'low']", "1", PORTAL_DENIED, NULL },
};

static const check painting[] = {
  { "schema", NULL, NULL, PORTAL_OK,
    "{'type': 'object', 'children': [{'key': 'width', 'type': 'number', 'meta': {'unit': 'mm'}}, {'key': 'color', 'type': "
    "'string', 'meta': {'unit': 'color'}}]}" },
  { "get", "[]", NULL, PORTAL_OK, "{'width': 3, 'color': '#ff8000'}" },
};

static const check ruling[] = {
  { "schema", NULL, NULL, PORTAL_OK,
    "{'type': 'object', 'children': [{'key': 'count', 'type': 'number'}, {'key': 'lit', 'type': 'boolean'}, {'key': 'note', 'type': "
    "'string'}, {'key': 'kept', 'type': 'number', 'meta': {'writable': true}}, {'key': 'asked', 'type': 'number', 'meta': "
    "{'writable': true}}, {'key': 'shown', 'type': 'number'}, {'key': 'fixed', 'type': 'string'}, {'key': 'sent', 'type': "
    "'string', 'meta': {'writable': true}}, {'key': 'quiet', 'type': 'boolean'}]}" },
  { "get", "[]", NULL, PORTAL_OK,
    "{'count': 0, 'lit': false, 'note': '', 'kept': 2, 'asked': 3, 'shown': 3, 'fixed': 'x', 'sent': 'y', 'quiet': false}" },
};

static const check setting[] = {
  { "set", "['kept']", "5", PORTAL_OK, NULL }, // written to its variable after its `.set`
  { "get", "['kept']", NULL, PORTAL_OK, "5" },
  { "set", "['kept']", "0", PORTAL_FAILED, NULL }, // rejected by its `.set`
  { "get", "['kept']", NULL, PORTAL_OK, "5" },     // and the variable is unchanged
  { "set", "['asked']", "9", PORTAL_OK, NULL },    // passed to its `.set`
  { "get", "['shown']", NULL, PORTAL_OK, "9" },
  { "set", "['shown']", "1", PORTAL_DENIED, NULL },
  { "set", "['fixed']", "'z'", PORTAL_DENIED, NULL },
  { "set", "['sent']", "'z'", PORTAL_OK, NULL },     // passed to its `.set`
  { "get", "['sent']", NULL, PORTAL_OK, "'y'" },     // and with no `.at`, its `.value` is unchanged
  { "set", "['sent']", "''", PORTAL_FAILED, NULL },  // rejected by its `.set`
  { "set", "['quiet']", "true", PORTAL_DENIED, NULL },
  { "set", "['count']", "1", PORTAL_DENIED, NULL },
};

static const check making[] = {
  { "call", "['number']", NULL, PORTAL_OK, "-7" },
  { "call", "['text']", NULL, PORTAL_OK, "'done'" },
  { "call", "['boolean']", NULL, PORTAL_OK, "true" },
  { "call", "['nothing']", NULL, PORTAL_OK, NULL },
  { "call", "['unread']", NULL, PORTAL_OK, NULL },
  { "call", "['fail']", "0", PORTAL_FAILED, "'the motor is busy'" },
  { "call", "['fail']", "1", PORTAL_DENIED, "'locked by the owner'" },
  { "call", "['fail']", "2", PORTAL_TIMEOUT, NULL },
  { "call", "['fail']", "3", PORTAL_FAILED, NULL },
  { "call", "['fail']", "4", PORTAL_FAILED, "'all is well'" },
  { "call", "['fail']", "5", PORTAL_FAILED, "'past the last code'" },
};

static int asked, wrong; // the tests that ran, and those with a different result

// Runs the test case's request on `space`, with a writer of `room` bytes, and prints one line. A `room` of 0 is
// enough bytes for any result. Any other `room` is fewer bytes than the result, which should then not fit.
static void run(const check *x, const portal_space *space, size_t room) {
  uint8_t forms[2][32], expected[512], bytes[room ? room : 512];
  portal_bytes path = made(x->path, PORTAL_WRITER(forms[0])), given = made(x->given, PORTAL_WRITER(forms[1]));
  portal_bytes right = made(x->answer, PORTAL_WRITER(expected));
  portal_writer w = PORTAL_WRITER(bytes);
  portal_code code = !strcmp(x->action, "schema") ? portal_space_schema(space, &w)
                     : !strcmp(x->action, "get")  ? portal_space_get(space, path, &w)
                     : !strcmp(x->action, "set")  ? portal_space_set(space, path, given)
                                                  : portal_space_call(space, path, given, &w);
  portal_bytes answer = portal_written(&w);
  bool fits = answer.at != NULL;
  bool fine = code == x->code && w.length == right.length && fits == !room && (!fits || !right.length || !memcmp(answer.at, right.at, right.length));
  asked++;
  wrong += !fine;
  printf("  %s  %s", fine ? "ok  " : "FAIL", x->action);
  values(path);
  values(given);
  if (room) printf(" into %zu bytes", room);
  printf("  ->  %s", codes[code]);
  if (fits) values(answer);
  else printf(", it does not fit: %zu bytes", w.length);
  printf("\n");
}

// Records a result that this program checks itself, and prints its line.
static void sure(bool fine, const char *what) {
  asked++;
  wrong += !fine;
  printf("  %s  %s\n", fine ? "ok  " : "FAIL", what);
}

int main(void) {
  // Not booleans, though each contains 21 or 20, the numbers of true and false: true in two bytes, which CBOR does not
  // allow, and three floats. A boolean is the single byte f5 or f4.
  static const struct {
    size_t size;
    uint8_t bytes[5];
  } longer[] = { { 2, { 0xf8, 0x15 } }, { 3, { 0xf9, 0x00, 0x15 } }, { 5, { 0xfa, 0x00, 0x00, 0x00, 0x15 } }, { 3, { 0xf9, 0x00, 0x14 } } };
  // Strings returned unchanged, each in a buffer of exactly its size, so that a byte read past its end is caught.
  static uint8_t longest[3 + 300] = { 0x79, 0x01, 0x2c }; // the head of a 300-byte string, then its bytes
  static const uint8_t one[] = { 0x61, '!' }, no_text[] = { 0x60 };
  static const struct {
    const uint8_t *at;
    size_t size;
    const char *what;
  } texts[] = { { longest, sizeof longest, "a string of 300 bytes" }, { one, sizeof one, "a string of one byte" },
                { no_text, sizeof no_text, "the empty string" } };
  for (size_t i = 3; i < sizeof longest; i++) longest[i] = (uint8_t)('a' + i % 26);

  for (size_t i = 0; i < sizeof checks / sizeof *checks; i++) run(&checks[i], &lamp, 0);
  for (size_t i = 0; i < sizeof longer / sizeof *longer; i++) {
    uint8_t form[16];
    portal_code code = portal_space_set(&lamp, made("['on']", PORTAL_WRITER(form)), (portal_bytes){ longer[i].bytes, longer[i].size });
    asked++;
    wrong += code != PORTAL_FAILED;
    printf("  %s  set [\"on\"]", code == PORTAL_FAILED ? "ok  " : "FAIL");
    for (size_t at = 0; at < longer[i].size; at++) printf(" %02x", longer[i].bytes[at]);
    printf("  ->  %s\n", codes[code]);
  }
  run(&(const check){ "schema", NULL, NULL, PORTAL_OK,
                      "{'type': 'object', 'children': [{'key': 'mix', 'type': 'function', 'meta': {'input': "
                      "{'type': 'object', 'children': [{'key': 'red', 'type': 'number', 'meta': {'unit': '%'}}]}}}]}" },
      &palette, 0);
  // results that do not fit in their writer
  run(&(const check){ "schema", NULL, NULL, PORTAL_OK, schema }, &lamp, 64);
  run(&(const check){ "get", "[]", NULL, PORTAL_OK, "{'on': true, 'model': 'A19', 'color': {'hue': 290}}" }, &lamp, 8);
  for (size_t i = 0; i < sizeof freezing / sizeof *freezing; i++) run(&freezing[i], &freezer, 0);

  // The light: the LED's initial value is not sent, and what the test writes to it does not go through `.set`.
  for (size_t i = 0; i < sizeof unlit / sizeof *unlit; i++) run(&unlit[i], &light, 0);
  sure(!sets && !pin, "the initial value of led, false, is not sent: set_led has not run");
  for (size_t i = 0; i < sizeof lighting / sizeof *lighting; i++) run(&lighting[i], &light, 0);
  sure(sets == 1 && pin, "set_led ran once, with true, before it was written to its variable");
  sure(led, "led, the program's own variable: true after the set");
  led = false;
  run(&(const check){ "get", "['led']", NULL, PORTAL_OK, "false" }, &light, 0);
  sure(sets == 1 && pin, "false, written to led by the program, was not passed to set_led: the pin is still on");
  for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) {
    uint8_t form[16], room[512];
    portal_writer w = PORTAL_WRITER(room);
    portal_code code = portal_space_call(&light, made("['echo']", PORTAL_WRITER(form)), (portal_bytes){ texts[i].at, texts[i].size }, &w);
    portal_bytes echoed = portal_written(&w);
    bool fine = code == PORTAL_OK && echoed.length == texts[i].size && !memcmp(echoed.at, texts[i].at, echoed.length);
    asked++;
    wrong += !fine;
    printf("  %s  call [\"echo\"] with %s, in a buffer of its size  ->  %s\n", fine ? "ok  " : "FAIL", texts[i].what,
           fine ? "the same bytes" : "something else");
  }

  // The blinker: the test changes one of its own variables before the space receives any request.
  sure(period == 500, "period, the program's own variable: 500, its initial value, before any request");
  high = 28;
  for (size_t i = 0; i < sizeof blinking / sizeof *blinking; i++) run(&blinking[i], &blinker, 0);
  sure(period == 250, "period: 250 after the set");

  // The rules: what can be set, and where the value is stored.
  sets = 0;
  for (size_t i = 0; i < sizeof ruling / sizeof *ruling; i++) run(&ruling[i], &rules, 0);
  sure(!sets, "no `.set` ran for the initial values");
  for (size_t i = 0; i < sizeof setting / sizeof *setting; i++) run(&setting[i], &rules, 0);
  sure(sets == 5, "a `.set` ran for each value that was passed to it, 5 times, and hush, of a property that cannot be set, never");
  sure(!count && !lit, "count and lit, the program's own variables: 0 and false, as nothing set them");
  kept = -1;
  lit = true;
  run(&(const check){ "get", "[]", NULL, PORTAL_OK,
                      "{'count': 0, 'lit': true, 'note': '', 'kept': -1, 'asked': 9, 'shown': 9, 'fixed': 'x', 'sent': 'y', 'quiet': false}" },
      &rules, 0);
  sure(sets == 5, "-1, written to kept by the program, was not passed to its `.set`, which rejects it");

  for (size_t i = 0; i < sizeof making / sizeof *making; i++) run(&making[i], &makers, 0);
  sure(PORTAL_SPACE_MAX_INPUTS == 8 && portal_space_valid(&eight) && !portal_space_valid(&nine),
       "a function with 8 inputs is valid, and one with 9 is not");
  run(&(const check){ "call", "['last']", "{'1': 1, '2': 2, '3': 3, '4': 4, '5': 5, '6': 6, '7': 7, '8': 8}", PORTAL_OK, "8" }, &eight, 0);
  run(&(const check){ "call", "['last']", "{'1': 1, '2': 2, '3': 3, '4': 4, '5': 5, '6': 6, '7': 7, '8': 8, '9': 9}", PORTAL_FAILED, misfit }, &nine, 0);
  for (size_t i = 0; i < sizeof painting / sizeof *painting; i++) run(&painting[i], &paint, 0);
  if (wrong) printf("%d of the %d results are NOT as the type specifies\n", wrong, asked);
  else printf("all %d results are as the type specifies\n", asked);
  return wrong ? 1 : 0;
}
