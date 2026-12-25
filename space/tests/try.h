// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// What the tests share: the spaces "lamp" and "freezer", their schemas, and a short notation for values. Each test
// is a separate program that includes this once.
#define PORTAL_SPACE_SHORT_NAMES
#include "portals_space.h"
#include <stdio.h>
#include <stdlib.h>

static const char *const codes[] = { "ok", "denied", "unknown", "failed", "gone", "timeout" };

// ── the lamp ─────────────────────────────────────────────────────────────────

static bool on = true;
static int32_t hue = 30;

// Accepts a hue from 0 to 359.
static bool check_hue(int32_t degrees) { return degrees >= 0 && degrees <= 359; }

// Turns the hue by a number of degrees, which must not be negative, and returns the new hue.
static portal_space_value spin(const portal_space_value *inputs) {
  if (inputs->number < 0) return portal_space_error(.reason = "the degrees must not be negative");
  hue = (hue + inputs->number % 360) % 360;
  return portal_space_number(hue);
}

PORTAL_SPACE(lamp,
    BOOLEAN(.key = "on", .at = &on, .writable = true),
    STRING(.key = "model", .value = "A19"),
    OBJECT(.key = "color", PROPERTIES(NUMBER(.key = "hue", .unit = "°", .at = &hue, .writable = true, .set = check_hue),
                                      FUNCTION(.key = "spin", .description = "turns the hue", .call = spin,
                                               .input = NUMBER(.unit = "°", .description = "the degrees to turn by"),
                                               .output = NUMBER(.unit = "°")))));

// Its schema, 319 bytes, in the short notation.
static const char schema[] = "{'type': 'object', 'children': [{'key': 'on', 'type': 'boolean', 'meta': {'writable': true}}, "
                             "{'key': 'model', 'type': 'string'}, {'key': 'color', 'type': 'object', 'children': ["
                             "{'key': 'hue', 'type': 'number', 'meta': {'unit': '°', 'writable': true}}, "
                             "{'key': 'spin', 'type': 'function', 'meta': {'description': 'turns the hue', "
                             "'input': {'type': 'number', 'meta': {'description': 'the degrees to turn by', 'unit': '°'}}, "
                             "'output': {'type': 'number', 'meta': {'unit': '°'}}}}]}]}";

// ── the freezer: a negative number, a string that is set, a function whose input is an object, one with no input ──

static int32_t temperature = -18;
static char label[8] = "peas"; // at most 7 bytes, and the terminating zero

// Sets the temperature and the label together, and returns the temperature.
static portal_space_value stock(const portal_space_value *inputs) {
  if (inputs[1].length >= sizeof label) return portal_space_error(.reason = "the label is too long");
  memcpy(label, inputs[1].string, inputs[1].length);
  label[inputs[1].length] = 0;
  temperature = inputs[0].number;
  return inputs[0];
}
// Has no input, so `inputs` is NULL, whatever payload arrived.
static portal_space_value defrost(const portal_space_value *inputs) {
  if (inputs) return portal_space_error();
  temperature = 4;
  return portal_space_none;
}

PORTAL_SPACE(freezer,
    NUMBER(.key = "celsius", .unit = "°C", .at = &temperature, .writable = true),
    STRING(.key = "label", .at = label, .size = sizeof label, .writable = true),
    FUNCTION(.key = "stock", .description = "sets the temperature and the label", .call = stock,
             .input = OBJECT(PROPERTIES(NUMBER(.key = "celsius", .unit = "°C"), STRING(.key = "label"))), .output = NUMBER(.unit = "°C")),
    FUNCTION(.key = "defrost", .call = defrost));

// Its schema, in the short notation.
static const char freezer_schema[] = "{'type': 'object', 'children': ["
                                     "{'key': 'celsius', 'type': 'number', 'meta': {'unit': '°C', 'writable': true}}, "
                                     "{'key': 'label', 'type': 'string', 'meta': {'writable': true}}, "
                                     "{'key': 'stock', 'type': 'function', "
                                     "'meta': {'description': 'sets the temperature and the label', "
                                     "'input': {'type': 'object', 'children': [{'key': 'celsius', 'type': 'number', "
                                     "'meta': {'unit': '°C'}}, {'key': 'label', 'type': 'string'}]}, "
                                     "'output': {'type': 'number', 'meta': {'unit': '°C'}}}}, "
                                     "{'key': 'defrost', 'type': 'function'}]}";

// ── a short notation for values: [ ] a list, { } a map, 'string', integers such as 5 and -5, true and false ──
// The tests act as the visitor with these: they write and read the CBOR themselves.

static const char *gap(const char *at) {
  while (*at == ' ' || *at == ',' || *at == ':') at++;
  return at;
}

// Writes the value at the start of the short notation, and returns what follows it.
static const char *build(const char *at, portal_writer *w) {
  at = gap(at);
  if (*at == '[' || *at == '{') {
    portal_writer counted = { NULL, 0, 0 };
    uint32_t items = 0;
    for (const char *item = gap(at + 1); *item != ']' && *item != '}'; items++) item = gap(build(item, &counted));
    portal_write(w, *at == '[' ? PORTAL_LIST : PORTAL_MAP, *at == '[' ? items : items / 2);
    at = gap(at + 1);
    while (*at != ']' && *at != '}') at = gap(build(at, w));
    return at + 1;
  }
  if (*at == '\'') {
    const char *end = strchr(at + 1, '\'');
    portal_write_bytes(w, PORTAL_TEXT, (portal_bytes){ (const uint8_t *)at + 1, (size_t)(end - at - 1) });
    return end + 1;
  }
  if (*at == 't' || *at == 'f') {
    portal_write(w, 7, *at == 't' ? 21 : 20);
    return at + (*at == 't' ? 4 : 5);
  }
  char *end;
  bool negative = *at == '-';
  uint32_t number = (uint32_t)strtoul(at + negative, &end, 10);
  portal_write(w, negative, negative ? number - 1 : number); // CBOR encodes a negative n as -1 - n
  if (end == at + negative) exit(3); // not valid short notation
  return end;
}

// Every value of the short notation, one after the other, written with `w`, a writer over the caller's buffer.
static portal_bytes made(const char *form, portal_writer w) {
  if (!form) return PORTAL_NONE;
  for (form = gap(form); *form; form = gap(form)) form = build(form, &w);
  if (!portal_written(&w).at) exit(3); // a buffer of the test is too small
  return portal_written(&w);
}

// Prints a value as JSON.
static void show(portal_reader *r) {
  uint8_t type = r->at && r->at != r->end ? (uint8_t)(*r->at >> 5) : 6; // 6, a tag, is never shown
  if (type == PORTAL_UINT) printf("%u", (unsigned)portal_read(r, type));
  else if (type == 1) printf("-%llu", (unsigned long long)portal_read(r, type) + 1); // a negative number
  else if (type == PORTAL_TEXT) {
    portal_bytes text = portal_read_bytes(r, type);
    printf("\"%.*s\"", (int)text.length, text.length ? (const char *)text.at : "");
  } else if (type == PORTAL_LIST || type == PORTAL_MAP) {
    uint32_t count = portal_read(r, type);
    printf("%s", type == PORTAL_LIST ? "[" : "{");
    for (uint32_t i = 0; i < count && r->at; i++) {
      if (i) printf(", ");
      show(r);
      if (type == PORTAL_MAP) {
        printf(": ");
        show(r);
      }
    }
    printf("%s", type == PORTAL_LIST ? "]" : "}");
  } else if (type == 7) printf("%s", portal_read(r, 7) == 21 ? "true" : "false");
  else {
    printf("?");
    r->at = NULL;
  }
}

// Prints each value in `bytes`, after a blank.
static void values(portal_bytes bytes) {
  for (portal_reader r = portal_reader_of(bytes); r.at && r.at != r.end;) {
    printf(" ");
    show(&r);
  }
}
