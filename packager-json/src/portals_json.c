// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The JSON packager: a frame and a value, converted between the JSON text of the paradigm and the CBOR bytes of the
// core's cbor.c. portals_json.h describes what it converts and how.
//
// THE TEXT
//
//   A connection frame    {"from":…,"to":…,"sync":…,"queue":[entry,…]}       [0, from, to, sync, [entry, ...]]
//   The ended frame       {"from":…,"to":…,"error":{"code":…,"message":…}}   [3, from, to, code, message?]
//   A frame of            {"v":…,"from":…,"to":…,…}                          [OTHER_VERSION, from, to]
//     another version
//   An entry that calls   {"index":…,"call":…,"payload":…}                    [index, name, payload?]
//   An entry that replies {"index":…,"reply":…,"payload":…}                   [index, reply, 0, payload?]
//                      or {"index":…,"reply":…,"error":{"code":…,"message":…}} [index, reply, code, message?]
//
// A code is a string in text and a number in bytes: denied 1, unknown 2, failed 3, gone 4, timeout 5. What counts is
// whether a key is present, not what its value is: "queue": null is a connection frame whose queue cannot be read,
// "payload": null is the payload null, and "v": null is the key of a frame of another version. Of such a frame, only the
// two ids are read. `sync`, `index` and `reply` are integers from 0 to 4294967295 in any notation (1, 1.0, 1e0), parsed
// the same way as a number in a value. 0 is passed through, and the core decides what to do with it.
//
// A PART THAT CANNOT BE READ
//
// The packager makes none of the decisions that the rules leave to the receiver: it writes each part that cannot be
// read, at the same position, as bytes that the core cannot read, and the core applies rules 14 and 15 to them.
// portal_cbor_unpack reads every item of a frame with portal_read or portal_read_bytes, and both fail on CBOR null (f6)
// whatever type they expect. So null replaces the first part that cannot be read, and its list ends there: the piece
// stops being whole at exactly that position, and the parts before it stay readable. Every list states the number of
// items it holds, so the bytes are well-formed CBOR. An entry is wrapped in a byte string, written <...> here.
//
//   `sync` missing, or not an integer in range                              [0, from, to, null]
//   `queue` not an array                                                    [0, from, to, sync, null]
//   an entry that is not an object, or has no readable `index`              <[null]>
//   a readable `index`, with both `call` and `reply`, with neither, with    <[index, null]>
//     a `call` that is not a non-empty string, or with a `reply` that
//     cannot be read
//   a call that also has `error`                                            <[index, name, null]>
//   a reply with both `payload` and `error`, an `error` that is not an      <[index, reply, null]>
//     object, or a `code` that is missing or not a string
//   a reply with a readable code, and a `message` that is not a string      <[index, reply, code, null]>
//   the ended frame: an `error` that is not an object, or a `code` that     [3, from, to, null]
//     is missing or not a string
//   the ended frame: a readable code, and a `message` that is not a         [3, from, to, code, null]
//     string
//
// The core reads a head that is not whole as a head that cannot be read: a known connection ends with failed, and for
// an unknown one the core responds with the ended frame and gone. For <[null]>, the core reads the entry's index as 0,
// which ends the connection when the core reaches the entry. Every other entry keeps its index, so the core skips it by
// its index when it is a duplicate or early, and ends the connection with failed when it is the next one. `reply` stays
// readable before null, because a visitor that is entering checks reply == 1 before it reads the rest: a reply to
// `@enter` that cannot be read ends the visit with failed. The ended frame is read as ended, with failed and no message
// when its code cannot be read, and with its code and no message when only its message cannot be read. Truncating a
// list instead would not work: [2, "read"], for a call that also carries an error, reads as a whole call.
//
// A PAYLOAD THAT CANNOT BE CONVERTED
//
// A payload that is nested too deep, or that holds a number too large for a 64-bit float, is not such a part: the core
// does not read payloads, so it can accept the entry. The payload becomes the byte FF: <[index, name, <ff>]>, or
// <[index, reply, 0, <ff>]>. In CBOR, FF ends an item of indefinite length. It is not a value, so every reader fails on
// it, and the connection stays open.
//
// HOW IT READS
//
// Text is first checked as JSON in one pass, which keeps a bit per open array or object, up to READ_DEPTH. Then it is
// walked: skipping a value only counts brackets. A value is converted token by token, and a payload or an entry is
// converted once to count its bytes and once more to write them.
//
// The head of a list or a map states how many items it has, which is known when its array or object ends. So one byte is
// reserved for the head, the items are counted while they are converted, and the head is written at the closing bracket.
// The head for 24 items or more is longer than one byte, so the items are moved to make room for it. Every function runs
// in time proportional to its input, except for these moves: a byte is moved at most once for each list or map around it
// that has 24 items or more.
//
// Text is converted with a stack of the start and the item count of each open list and map, and bytes are read with a
// stack of the items left in each, both up to VALUE_DEPTH.

#include "portals_json.h"
#include <float.h>
#include <stdio.h>
#include <stdlib.h>

// How deep text is read, and how deep a value is converted. A frame as text has 3 levels around a payload. Text is read
// deeper than a value is converted, so a payload from a side with a higher limit fails only its call: the frame is read,
// and the payload in it becomes the byte FF.
enum { READ_DEPTH = PORTAL_JSON_DEPTH > 512 ? 2 * PORTAL_JSON_DEPTH : 1024, VALUE_DEPTH = PORTAL_JSON_DEPTH };
typedef char portal_json_depth[PORTAL_JSON_DEPTH >= 2 && PORTAL_JSON_DEPTH <= 16384 ? 1 : -1];
enum { CBOR_NULL = 0xf6, NO_VALUE = 0xff };   // CBOR null marks a part that cannot be read, and FF a payload that cannot be converted
enum { OTHER_VERSION = 9 };                   // the first item of a frame of another version: the core reads any number except 0 and 3 as one

// `double` must be IEEE 754 binary64, and `float` binary32: otherwise this line fails to compile.
typedef char binary64[sizeof(double) == 8 && sizeof(float) == 4 && DBL_MANT_DIG == 53 && FLT_MANT_DIG == 24 ? 1 : -1];

// ───────────────────────────────── writing ───────────────────────────────────

// Writes bytes if they fit, and counts them in any case. The count stops at SIZE_MAX instead of wrapping around.
static void put(portal_writer *w, const void *bytes, size_t length) {
  if (length && w->length <= w->capacity && length <= w->capacity - w->length) memcpy(w->bytes + w->length, bytes, length);
  w->length = length <= SIZE_MAX - w->length ? w->length + length : SIZE_MAX;
}

static void put_text(portal_writer *w, const char *text) {
  put(w, text, strlen(text));
}

// Writes the head of a CBOR item: its major type, and a number in the shortest of 1, 2, 3, 5 or 9 bytes.
static void head(portal_writer *w, unsigned major, uint64_t number) {
  uint8_t bytes[9];
  size_t size = number < 24 ? 1 : number < 0x100 ? 2 : number < 0x10000 ? 3 : number <= 0xFFFFFFFF ? 5 : 9;
  bytes[0] = (uint8_t)(major << 5 | (size == 1 ? number : size == 2 ? 24 : size == 3 ? 25 : size == 5 ? 26 : 27));
  for (size_t i = 1; i < size; i++) bytes[i] = (uint8_t)(number >> 8 * (size - 1 - i));
  put(w, bytes, size);
}

static void put_null(portal_writer *w) {
  put(w, (const uint8_t[]){ CBOR_NULL }, 1);
}

// ───────────────────────────────── checking text ─────────────────────────────

// Returns the length of the UTF-8 character at `at`, or 0 if it is not a valid character: an overlong encoding, a
// surrogate, a code point above U+10FFFF, or a truncated character.
static size_t utf8_length(const uint8_t *at, const uint8_t *end) {
  uint8_t first = *at, low = 0x80, high = 0xBF;
  size_t length = first < 0x80 ? 1 : first < 0xC2 ? 0 : first < 0xE0 ? 2 : first < 0xF0 ? 3 : first < 0xF5 ? 4 : 0;
  if (!length || (size_t)(end - at) < length) return 0;
  if (first == 0xE0) low = 0xA0;
  if (first == 0xED) high = 0x9F;
  if (first == 0xF0) low = 0x90;
  if (first == 0xF4) high = 0x8F;
  if (length > 1 && (at[1] < low || at[1] > high)) return 0;
  for (size_t i = 2; i < length; i++)
    if ((at[i] & 0xC0) != 0x80) return 0;
  return length;
}

static const uint8_t *skip_whitespace(const uint8_t *at, const uint8_t *end) {
  while (at < end && (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r')) at++;
  return at;
}

static const uint8_t *digits_end(const uint8_t *at, const uint8_t *end) {
  while (at < end && *at >= '0' && *at <= '9') at++;
  return at;
}

// Returns the value of four hex digits, or -1 if they are not all hex digits.
static long hex4(const uint8_t *at) {
  long number = 0;
  for (size_t i = 0; i < 4; i++) {
    uint8_t c = at[i];
    int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (digit < 0) return -1;
    number = number << 4 | digit;
  }
  return number;
}

// Each of these returns where the token at `at` ends, or NULL if it is not one.

static const uint8_t *string_end(const uint8_t *at, const uint8_t *end) {
  for (at++; at < end;) {
    if (*at == '"') return at + 1;
    if (*at == '\\') {
      uint8_t c = end - at < 2 ? 0 : at[1];
      bool simple = c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' || c == 'r' || c == 't';
      if (c == 'u' ? end - at < 6 || hex4(at + 2) < 0 : !simple) return NULL;
      at += c == 'u' ? 6 : 2;
    } else {
      size_t length = *at < 0x20 ? 0 : utf8_length(at, end); // an unescaped control character is not JSON
      if (!length) return NULL;
      at += length;
    }
  }
  return NULL;
}

static const uint8_t *number_end(const uint8_t *at, const uint8_t *end) {
  if (at < end && *at == '-') at++;
  if (at == end || *at < '0' || *at > '9') return NULL;
  at = *at == '0' ? at + 1 : digits_end(at, end); // no leading zero
  if (at < end && *at == '.') {
    const uint8_t *fraction = at + 1;
    if ((at = digits_end(fraction, end)) == fraction) return NULL;
  }
  if (at < end && (*at == 'e' || *at == 'E')) {
    const uint8_t *exponent = ++at < end && (*at == '+' || *at == '-') ? at + 1 : at;
    if ((at = digits_end(exponent, end)) == exponent) return NULL;
  }
  return at;
}

static const uint8_t *scalar_end(const uint8_t *at, const uint8_t *end) {
  static const char *const literals[] = { "true", "false", "null" };
  if (*at == '"') return string_end(at, end);
  if (*at == '-' || (*at >= '0' && *at <= '9')) return number_end(at, end);
  for (size_t i = 0; i < 3; i++) {
    size_t length = strlen(literals[i]);
    if ((size_t)(end - at) >= length && !memcmp(at, literals[i], length)) return at + length;
  }
  return NULL;
}

// Reads a member's key and its colon, and returns where its value starts.
static const uint8_t *key_end(const uint8_t *at, const uint8_t *end) {
  if (at == end || *at != '"' || !(at = string_end(at, end))) return NULL;
  at = skip_whitespace(at, end);
  return at < end && *at == ':' ? skip_whitespace(at + 1, end) : NULL;
}

// Returns whether the text is one JSON value, optionally surrounded by whitespace, nested at most READ_DEPTH levels
// deep.
static bool is_json(const uint8_t *at, const uint8_t *end) {
  uint8_t objects[(READ_DEPTH + 7) / 8] = { 0 }; // bit d is set when the array or object at depth d is an object
  size_t depth = 0;
  for (at = skip_whitespace(at, end);;) {
    if (at == end) return false; // a value must start here
    if (*at == '[' || *at == '{') {
      bool object = *at == '{';
      if (depth == READ_DEPTH) return false;
      if (object) objects[depth / 8] = (uint8_t)(objects[depth / 8] | 1u << depth % 8);
      else objects[depth / 8] = (uint8_t)(objects[depth / 8] & ~(1u << depth % 8));
      depth++;
      at = skip_whitespace(at + 1, end);
      if (at == end || *at != (object ? '}' : ']')) {
        if (object && !(at = key_end(at, end))) return false;
        continue; // its first member
      }
      at++, depth--; // an empty array or object
    } else if (!(at = scalar_end(at, end))) {
      return false;
    }
    for (;;) { // a value has ended: a comma follows, or the end of an array or an object, or the end of the text
      at = skip_whitespace(at, end);
      if (!depth) return at == end;
      if (at == end) return false;
      bool object = objects[(depth - 1) / 8] >> (depth - 1) % 8 & 1;
      if (*at == ',') {
        at = skip_whitespace(at + 1, end);
        if (object && !(at = key_end(at, end))) return false;
        break;
      }
      if (*at != (object ? '}' : ']')) return false;
      at++, depth--;
    }
  }
}

// ───────────────────────────────── walking text ──────────────────────────────
// The text is JSON, checked by is_json, so these functions only find where strings and values end, and never read past
// `end`.

static const uint8_t *skip_string(const uint8_t *at, const uint8_t *end) {
  for (at++; at < end && *at != '"'; at++)
    if (*at == '\\' && end - at > 1) at++;
  return at < end ? at + 1 : end;
}

// Returns where the value at `at` ends. Inside arrays and objects it only counts brackets.
static const uint8_t *skip(const uint8_t *at, const uint8_t *end) {
  size_t depth = 0;
  do {
    if (at >= end) return end;
    if (*at == '"') at = skip_string(at, end);
    else if (*at == '[' || *at == '{') depth++, at++;
    else if (*at == ']' || *at == '}') depth--, at++;
    else if (depth) at++;
    else at = *at == '-' || (*at >= '0' && *at <= '9') ? number_end(at, end) : scalar_end(at, end);
  } while (depth);
  return at ? at : end;
}

// Iterates over the members of an array or an object: `value` is the current member, and `key` is its key in an object.
typedef struct {
  const uint8_t *at, *end, *key, *value;
  bool object;
} iterator;

static iterator iterate(const uint8_t *at, const uint8_t *end) {
  iterator m = { skip_whitespace(at + 1, end), end, NULL, NULL, *at == '{' };
  return m;
}

// Moves to the next member. Returns false after the last one.
static bool next_member(iterator *m) {
  if (m->at >= m->end || *m->at == ']' || *m->at == '}') return false;
  if (m->object) {
    m->key = m->at;
    m->at = skip_whitespace(skip_string(m->at, m->end), m->end);
    m->at = skip_whitespace(m->at + (m->at < m->end), m->end); // the colon
  }
  m->value = m->at;
  m->at = skip_whitespace(skip(m->at, m->end), m->end);
  if (m->at < m->end && *m->at == ',') m->at = skip_whitespace(m->at + 1, m->end);
  return true;
}

static size_t count_items(const uint8_t *at, const uint8_t *end) {
  size_t count = 0;
  for (iterator m = iterate(at, end); next_member(&m);) count++;
  return count;
}

// ───────────────────────────────── text to bytes ─────────────────────────────

// Writes the characters of the string at `at` as UTF-8, with every escape decoded. A surrogate pair becomes one
// character, and an unpaired surrogate becomes U+FFFD.
static void text_in(portal_writer *w, const uint8_t *at, const uint8_t *end) {
  static const uint8_t leads[] = { 0, 0, 0xC0, 0xE0, 0xF0 }; // the first byte of a character of 2, 3 or 4 bytes
  for (at++; at < end && *at != '"';) {
    const uint8_t *run = at;
    while (at < end && *at != '"' && *at != '\\') at++;
    put(w, run, (size_t)(at - run));
    if (end - at < 2 || *at == '"') break;
    uint8_t c = at[1];
    uint32_t point = c == 'b' ? 8 : c == 'f' ? 12 : c == 'n' ? 10 : c == 'r' ? 13 : c == 't' ? 9 : c;
    at += 2;
    if (c == 'u' && end - at >= 4) {
      point = (uint32_t)hex4(at);
      at += 4;
      long low = point >= 0xD800 && point < 0xDC00 && end - at >= 6 && at[0] == '\\' && at[1] == 'u' ? hex4(at + 2) : -1;
      if (low >= 0xDC00 && low < 0xE000) {
        point = 0x10000 + ((point - 0xD800) << 10) + ((uint32_t)low - 0xDC00);
        at += 6;
      }
      if (point >= 0xD800 && point < 0xE000) point = 0xFFFD; // an unpaired surrogate
    }
    uint8_t bytes[4];
    size_t length = point < 0x80 ? 1 : point < 0x800 ? 2 : point < 0x10000 ? 3 : 4;
    bytes[0] = (uint8_t)(leads[length] | point >> 6 * (length - 1));
    for (size_t i = 1; i < length; i++) bytes[i] = (uint8_t)(0x80 | (point >> 6 * (length - 1 - i) & 0x3F));
    put(w, bytes, length);
  }
}

// A number as CBOR: `major` 0 for an unsigned integer, 1 for a negative one, whose head holds -1 minus the integer,
// 7 for a 64-bit float in `real`, and TOO_LARGE for a number too large for a 64-bit float.
enum { TOO_LARGE = 255, MAX_DIGITS = 768 }; // digits after the first 768 only decide how a 64-bit float rounds
typedef struct {
  unsigned major;
  uint64_t head;
  double real;
} json_number;

// Returns the 64-bit float nearest to the `count` digits in `buffer` times ten to the power `exponent`. strtod reads
// them with no decimal point, so the locale does not affect the result. `buffer` must have 24 free bytes after the
// digits, for the exponent.
static double parse_decimal(char *buffer, size_t count, int64_t exponent) {
  char *at = buffer + count, digits[20];
  uint64_t magnitude = exponent < 0 ? (uint64_t)-(exponent + 1) + 1 : (uint64_t)exponent;
  size_t length = 0;
  do digits[length++] = (char)('0' + magnitude % 10);
  while (magnitude /= 10);
  *at++ = 'e';
  if (exponent < 0) *at++ = '-';
  while (length) *at++ = digits[--length];
  *at = 0;
  return strtod(buffer, NULL);
}

static json_number number_in(const uint8_t *at, const uint8_t *end) {
  const uint8_t *digits = at + (*at == '-'), *stop = digits_end(digits, end), *token = number_end(at, end);
  bool negative = *at == '-', fits = true;
  uint64_t integer = 0;
  for (const uint8_t *d = digits; d < stop; d++) {
    unsigned digit = (unsigned)(*d - '0');
    fits = fits && integer <= (UINT64_MAX - digit) / 10;
    if (fits) integer = integer * 10 + digit;
  }
  // -0 is 0.
  if (stop == token && fits) return (json_number){ negative && integer, negative && integer ? integer - 1 : integer, 0 };
  if (stop == token && negative && stop - digits == 20 && !memcmp(digits, "18446744073709551616", 20))
    return (json_number){ 1, UINT64_MAX, 0 };
  // Any other number is read as a 64-bit float, from its significant digits.
  char buffer[MAX_DIGITS + 1 + 24];
  size_t count = 0;
  int64_t exponent = 0, power = 0;
  bool fraction = false, truncated = false;
  const uint8_t *d = digits;
  for (; d < token && *d != 'e' && *d != 'E'; d++) {
    if (*d == '.') {
      fraction = true;
      continue;
    }
    exponent -= fraction ? 1 : 0;
    if (*d == '0' && !count) continue; // a leading zero
    if (count < MAX_DIGITS) buffer[count++] = (char)*d;
    else exponent++, truncated = truncated || *d != '0';
  }
  if (truncated) buffer[count++] = '1', exponent--;  // the digits that were cut are not all zero
  bool negative_exponent = d < token && d[1] == '-'; // an exponent has a digit after its `e` and sign
  if (d < token)
    for (d += d[1] == '-' || d[1] == '+' ? 2 : 1; d < token; d++)
      if (power < 1000000000000000) power = power * 10 + (*d - '0'); // far beyond the range of a 64-bit float
  double real = count ? parse_decimal(buffer, count, exponent + (negative_exponent ? -power : power)) : 0;
  real = negative ? -real : real;
  if (!(real <= DBL_MAX && real >= -DBL_MAX)) return (json_number){ TOO_LARGE, 0, 0 };
  if (real >= 0 && real < 18446744073709551616.0 && (double)(uint64_t)real == real) return (json_number){ 0, (uint64_t)real, 0 };
  double magnitude = -real;
  if (real < 0 && magnitude == 18446744073709551616.0) return (json_number){ 1, UINT64_MAX, 0 };
  if (real < 0 && magnitude < 18446744073709551616.0 && (double)(uint64_t)magnitude == magnitude)
    return (json_number){ 1, (uint64_t)magnitude - 1, 0 };
  return (json_number){ 7, 0, real };
}

static void put_double(portal_writer *w, double real) {
  uint64_t bits;
  uint8_t bytes[9] = { 0xfb };
  memcpy(&bits, &real, sizeof bits);
  for (size_t i = 1; i < 9; i++) bytes[i] = (uint8_t)(bits >> 8 * (8 - i));
  put(w, bytes, sizeof bytes);
}

// Writes the string at `at` as a CBOR text string.
static void string_in(portal_writer *w, const uint8_t *at, const uint8_t *end) {
  portal_writer size = { NULL, 0, 0 };
  text_in(&size, at, end);
  head(w, PORTAL_TEXT, size.length);
  text_in(w, at, end);
}

// Writes the head of a list or a map whose items are already written. `start` is the position of the byte that was
// reserved for the head, and the items follow it. If the head is longer than that byte, the items are moved.
static void head_before_items(portal_writer *w, size_t start, unsigned major, size_t count) {
  uint8_t bytes[9];
  portal_writer h = { bytes, sizeof bytes, 0 };
  head(&h, major, count);
  size_t size = h.length, items = w->length - start - 1;
  put(w, bytes, size - 1); // extends the result by the bytes that were not reserved
  if (w->length > w->capacity) return;
  if (size > 1) memmove(w->bytes + start + size, w->bytes + start + 1, items);
  memcpy(w->bytes + start, bytes, size);
}

// Writes the value at `at` as CBOR, one token after another, and the head of a list or a map after its items. Returns
// false if it cannot be converted: arrays and objects nested deeper than VALUE_DEPTH, or a number too large for a 64-bit
// float.
static bool value_in(portal_writer *w, const uint8_t *at, const uint8_t *end) {
  size_t starts[VALUE_DEPTH], counts[VALUE_DEPTH], depth = 0; // for each open list and map
  do {
    at = skip_whitespace(at, end);
    if (at >= end) return false;
    uint8_t c = *at;
    if (c == '[' || c == '{') {
      if (depth == VALUE_DEPTH) return false;
      at = skip_whitespace(at + 1, end);
      starts[depth] = w->length;
      counts[depth++] = at < end && *at != ']' && *at != '}'; // the first item, and each comma adds one more
      put(w, (const uint8_t[]){ 0 }, 1);                      // the byte reserved for the head
    } else if (c == ']' || c == '}') {
      depth--, at++;
      head_before_items(w, starts[depth], c == ']' ? PORTAL_LIST : PORTAL_MAP, counts[depth]);
    } else if (c == ',') {
      counts[depth - 1]++, at++;
    } else if (c == ':') {
      at++;
    } else if (c == '"') {
      string_in(w, at, end);
      at = skip_string(at, end);
    } else if (c == 't' || c == 'f' || c == 'n') {
      put(w, (const uint8_t[]){ c == 't' ? 0xf5 : c == 'f' ? 0xf4 : CBOR_NULL }, 1);
      at += c == 'f' ? 5 : 4;
    } else {
      json_number number = number_in(at, end);
      if (number.major == TOO_LARGE) return false;
      if (number.major == 7) put_double(w, number.real);
      else head(w, number.major, number.head);
      at = number_end(at, end);
    }
  } while (depth);
  return true;
}

// ───────────────────────────────── frames from text ──────────────────────────

// Decodes the string at `at` into `buffer`: returns its length, which is above `size` if it does not fit, and SIZE_MAX
// if the value is not a string.
static size_t decode_string(const uint8_t *at, const uint8_t *end, uint8_t *buffer, size_t size) {
  portal_writer w = { buffer, size, 0 };
  if (*at != '"') return SIZE_MAX;
  text_in(&w, at, end);
  return w.length;
}

// Finds the members of the object at `at` that `keys` names: found[i] is the value of the last member whose key is
// keys[i], or NULL. Other members are ignored.
static void find_members(const uint8_t *at, const uint8_t *end, const char *const *keys, size_t count, const uint8_t **found) {
  for (size_t i = 0; i < count; i++) found[i] = NULL;
  for (iterator m = iterate(at, end); next_member(&m);) {
    uint8_t buffer[8];
    size_t length = decode_string(m.key, end, buffer, sizeof buffer);
    for (size_t i = 0; i < count; i++)
      if (length == strlen(keys[i]) && !memcmp(buffer, keys[i], length)) found[i] = m.value;
  }
}

// Returns whether the value at `at`, which may be NULL, is an integer from 0 to 4294967295, and stores that number in
// `number`.
static bool read_uint32(const uint8_t *at, const uint8_t *end, uint32_t *number) {
  if (!at || !(*at == '-' || (*at >= '0' && *at <= '9'))) return false;
  json_number read = number_in(at, end);
  *number = (uint32_t)read.head;
  return read.major == 0 && read.head <= UINT32_MAX;
}

// Returns the code of the error at `at`, which may be NULL, and stores its `message`, or NULL, in `message`. Returns 0
// if the error cannot be read: it is not an object, or its code is missing or not a string. A code that is not one of
// the five is returned as failed.
static uint32_t code_of(const uint8_t *at, const uint8_t *end, const uint8_t **message) {
  static const char *const keys[] = { "code", "message" };
  static const char *const codes[] = { "denied", "unknown", "failed", "gone", "timeout" };
  const uint8_t *found[2];
  uint8_t buffer[8];
  if (!at || *at != '{') return 0;
  find_members(at, end, keys, 2, found);
  size_t length = found[0] ? decode_string(found[0], end, buffer, sizeof buffer) : SIZE_MAX;
  if (length == SIZE_MAX) return 0;
  *message = found[1];
  for (uint32_t code = PORTAL_DENIED; code <= PORTAL_TIMEOUT; code++)
    if (length == strlen(codes[code - 1]) && !memcmp(buffer, codes[code - 1], length)) return code;
  return PORTAL_FAILED;
}

static void message_in(portal_writer *w, const uint8_t *at, const uint8_t *end) {
  if (*at == '"') string_in(w, at, end);
  else put_null(w);
}

// Writes the value at `at` wrapped in a byte string, or NO_VALUE in one if it cannot be converted.
static void payload_in(portal_writer *w, const uint8_t *at, const uint8_t *end) {
  portal_writer size = { NULL, 0, 0 };
  bool converts = value_in(&size, at, end);
  head(w, PORTAL_BYTES, converts ? size.length : 1);
  if (converts) value_in(w, at, end);
  else put(w, (const uint8_t[]){ NO_VALUE }, 1);
}

// Writes one entry of a queue, before it is wrapped. The first part that cannot be read becomes null, and ends its
// list.
static void entry_in(portal_writer *w, const uint8_t *at, const uint8_t *end) {
  static const char *const keys[] = { "index", "call", "reply", "payload", "error" };
  const uint8_t *found[5] = { NULL }, *message = NULL;
  uint32_t index, reply;
  if (*at == '{') find_members(at, end, keys, 5, found);
  const uint8_t *call = found[1], *replies = found[2], *payload = found[3], *error = found[4];
  if (!read_uint32(found[0], end, &index)) { // also an entry that is not an object
    head(w, PORTAL_LIST, 1);
    put_null(w);
    return;
  }
  size_t name = call ? decode_string(call, end, NULL, 0) : 0; // SIZE_MAX if it is not a string
  if (!call == !replies || (call && (!name || name == SIZE_MAX)) || (replies && !read_uint32(replies, end, &reply))) {
    head(w, PORTAL_LIST, 2);
    head(w, PORTAL_UINT, index);
    put_null(w);
    return;
  }
  if (call) { // [index, name, payload?]: a call carries no error
    head(w, PORTAL_LIST, payload || error ? 3 : 2);
    head(w, PORTAL_UINT, index);
    string_in(w, call, end);
    if (error) put_null(w);
    else if (payload) payload_in(w, payload, end);
    return;
  }
  uint32_t code = error && !payload ? code_of(error, end, &message) : 0;
  head(w, PORTAL_LIST, (error && !code) || !(payload || message) ? 3 : 4); // [index, reply, code, body?]
  head(w, PORTAL_UINT, index);
  head(w, PORTAL_UINT, reply);
  if (error && !code) { // both payload and error, or an error that cannot be read
    put_null(w);
    return;
  }
  head(w, PORTAL_UINT, code);
  if (message) message_in(w, message, end);
  else if (payload) payload_in(w, payload, end);
}

// Writes the start of a frame, which is a list of this many items: [which, from, to, ...].
static void start_in(portal_writer *w, uint32_t items, uint32_t which, const portal_bytes ids[2]) {
  head(w, PORTAL_LIST, items);
  head(w, PORTAL_UINT, which);
  for (size_t i = 0; i < 2; i++) {
    head(w, PORTAL_TEXT, ids[i].length);
    put(w, ids[i].at, ids[i].length);
  }
}

bool portal_json_to_frame(portal_bytes text, portal_writer *frame) {
  static const char *const keys[] = { "from", "to", "sync", "queue", "error", "v" };
  const uint8_t *at = text.at, *end = at ? at + text.length : NULL, *found[6], *message = NULL;
  uint8_t from[36], to[36];
  if (!at || !is_json(at, end) || *(at = skip_whitespace(at, end)) != '{') return false;
  find_members(at, end, keys, 6, found);
  portal_bytes ids[2] = { { from, found[0] ? decode_string(found[0], end, from, sizeof from) : 0 },
                          { to, found[1] ? decode_string(found[1], end, to, sizeof to) : 0 } };
  if (!portal_is_id(ids[0]) || !portal_is_id(ids[1])) return false; // rule 13
  if (found[5]) { // the key `v`: nothing else in a frame of another version is read (rule 20)
    start_in(frame, 3, OTHER_VERSION, ids);
    return true;
  }
  const uint8_t *sync = found[2], *queue = found[3], *error = found[4];
  if (!queue == !error) return false; // rule 13
  uint32_t code = error ? code_of(error, end, &message) : 0, number = 0;
  bool synced = !error && read_uint32(sync, end, &number);
  start_in(frame, error ? (code ? 4 + (message != NULL) : 4) : synced ? 5 : 4, error ? 3 : 0, ids);
  if (error) { // [3, from, to, code, message?]: an error that cannot be read still ends the connection
    if (!code) put_null(frame);
    else head(frame, PORTAL_UINT, code);
    if (message) message_in(frame, message, end);
    return true;
  }
  if (!synced || *queue != '[') { // [0, from, to, null] or [0, from, to, sync, null]
    if (synced) head(frame, PORTAL_UINT, number);
    put_null(frame);
    return true;
  }
  head(frame, PORTAL_UINT, number); // [0, from, to, sync, [<entry>, ...]]
  head(frame, PORTAL_LIST, count_items(queue, end));
  for (iterator m = iterate(queue, end); next_member(&m);) {
    portal_writer size = { NULL, 0, 0 };
    entry_in(&size, m.value, end);
    head(frame, PORTAL_BYTES, size.length);
    entry_in(frame, m.value, end);
  }
  return true;
}

bool portal_json_to_value(portal_bytes text, portal_writer *value) {
  const uint8_t *at = text.at, *end = at ? at + text.length : NULL;
  return at && is_json(at, end) && value_in(value, at, end);
}

// ───────────────────────────────── bytes to text ─────────────────────────────

// Writes the decimal digits of a number, or of the number plus one, which can be as large as 18446744073709551616.
static void digits_out(portal_writer *w, uint64_t number, bool plus_one) {
  char digits[21];
  size_t at = sizeof digits, i = sizeof digits;
  do digits[--at] = (char)('0' + number % 10);
  while (number /= 10);
  while (plus_one && i > at && digits[i - 1] == '9') digits[--i] = '0';
  if (plus_one && i > at) digits[i - 1] = (char)(digits[i - 1] + 1);
  else if (plus_one) digits[--at] = '1';
  put(w, digits + at, sizeof digits - at);
}

// Writes text as a JSON string. Returns false if it is not valid UTF-8, which has no JSON form.
static bool string_out(portal_writer *w, portal_bytes text) {
  static const char hex[] = "0123456789abcdef";
  const uint8_t *at = text.at, *end = text.length ? at + text.length : at;
  put(w, "\"", 1);
  while (at != end) {
    const uint8_t *run = at;
    while (at != end && *at >= 0x20 && *at < 0x80 && *at != '"' && *at != '\\') at++;
    put(w, run, (size_t)(at - run));
    if (at == end) break;
    uint8_t c = *at;
    size_t length = c < 0x80 ? 1 : utf8_length(at, end);
    if (!length) return false;
    if (c >= 0x80) put(w, at, length);
    else if (c == '"' || c == '\\') put(w, (const char[]){ '\\', (char)c }, 2);
    else if (c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t')
      put(w, (const char[]){ '\\', c == '\b' ? 'b' : c == '\f' ? 'f' : c == '\n' ? 'n' : c == '\r' ? 'r' : 't' }, 2);
    else put(w, (const char[]){ '\\', 'u', '0', '0', hex[c >> 4], hex[c & 15] }, 6); // any other control character
    at += length;
  }
  put(w, "\"", 1);
  return true;
}

// Writes a finite 64-bit float as the shortest decimal that reads back as the same float, in the format that JavaScript
// uses for a number: plain digits from 1e-6 up to 1e21, and an exponent outside that range.
static void real_text(portal_writer *w, double real) {
  char buffer[17 + 24], text[40];
  size_t count = 0;
  int64_t exponent = 0; // the float is the digits in `buffer` times ten to this power
  if (real < 0) put(w, "-", 1), real = -real;
  if (real == 0) { // and -0
    put(w, "0", 1);
    return;
  }
  for (int precision = 1; precision <= 17; precision++) {
    snprintf(text, sizeof text, "%.*e", precision - 1, real); // the nearest decimal of this many digits
    const char *at = text;
    for (count = 0; *at && *at != 'e'; at++) // the decimal point is skipped, whichever character the locale uses
      if (*at >= '0' && *at <= '9' && count < 17) buffer[count++] = *at;
    bool negative_exponent = *at && at[1] == '-';
    for (exponent = 0, at += *at ? 2 : 0; *at >= '0' && *at <= '9'; at++) exponent = exponent * 10 + (*at - '0');
    exponent = (negative_exponent ? -exponent : exponent) - (int64_t)count + 1;
    if (parse_decimal(buffer, count, exponent) == real) break;
    // At a power of two, the nearest decimal below may not read back while the next one up does.
    size_t i = count;
    while (i && buffer[i - 1] == '9') buffer[--i] = '0';
    if (i) buffer[i - 1] = (char)(buffer[i - 1] + 1);
    else buffer[0] = '1', exponent++;
    if (parse_decimal(buffer, count, exponent) == real) break;
  }
  while (count > 1 && buffer[count - 1] == '0') count--, exponent++;
  int64_t point = (int64_t)count + exponent; // the decimal point comes after this many digits
  if ((int64_t)count <= point && point <= 21) { // 1500
    put(w, buffer, count);
    for (int64_t i = (int64_t)count; i < point; i++) put(w, "0", 1);
  } else if (0 < point && point <= 21) { // 1.5
    put(w, buffer, (size_t)point);
    put(w, ".", 1);
    put(w, buffer + point, count - (size_t)point);
  } else if (-6 < point && point <= 0) { // 0.0015
    put(w, "0.", 2);
    for (int64_t i = point; i < 0; i++) put(w, "0", 1);
    put(w, buffer, count);
  } else { // 1.5e-7, 1.5e+21
    put(w, buffer, 1);
    if (count > 1) put(w, ".", 1), put(w, buffer + 1, count - 1);
    put(w, point > 0 ? "e+" : "e-", 2);
    digits_out(w, (uint64_t)(point > 0 ? point - 1 : 1 - point), false);
  }
}

// Converts a 16-bit, 32-bit or 64-bit float to a 64-bit float. Returns false for a NaN or an infinity.
static bool real_of(unsigned info, uint64_t bits, double *real) {
  if (info == 25) { // a half: sign, 5 bits of exponent, 10 of fraction
    unsigned exponent = (unsigned)(bits >> 10 & 31);
    double magnitude = (double)(bits & 1023);
    if (exponent == 31) return false;
    if (exponent) magnitude += 1024;
    else exponent = 1;
    for (; exponent < 25; exponent++) magnitude /= 2; // times 2 to the power exponent - 25, which is exact
    for (; exponent > 25; exponent--) magnitude *= 2;
    *real = bits >> 15 & 1 ? -magnitude : magnitude;
    return true;
  }
  if (info == 26) {
    uint32_t single = (uint32_t)bits;
    float value;
    memcpy(&value, &single, sizeof value);
    *real = value;
  } else {
    memcpy(real, &bits, sizeof *real);
  }
  return *real == *real && *real <= DBL_MAX && *real >= -DBL_MAX;
}

// Reads the head of the next item: its major type, its additional information, and its number, which may be held in the
// next 1, 2, 4 or 8 bytes. Returns false if there is no next item, or if its head has an indefinite length or a
// reserved form.
static bool item(portal_reader *r, unsigned *major, unsigned *info, uint64_t *number) {
  if (r->at == r->end) return false;
  *major = *r->at >> 5, *info = *r->at++ & 31u;
  size_t more = *info < 24 ? 0 : *info < 28 ? (size_t)1 << (*info - 24) : SIZE_MAX;
  if (more > (size_t)(r->end - r->at)) return false;
  for (*number = more ? 0 : *info; more--;) *number = *number << 8 | *r->at++;
  return true;
}

// Writes a CBOR value as JSON text, one item after another. Returns false if it has no JSON form.
static bool value_out(portal_writer *w, portal_bytes value) {
  size_t items_left[VALUE_DEPTH], depth = 0; // for each open list and map, where a map counts keys and values
  uint8_t maps[(VALUE_DEPTH + 7) / 8] = { 0 }; // bit d is set when the list or map at depth d is a map
  portal_reader r = portal_reader_of(value);
  if (!value.length) return false;
  for (;;) {
    unsigned major, info;
    uint64_t number;
    double real;
    bool key = depth && maps[(depth - 1) / 8] >> (depth - 1) % 8 & 1 && items_left[depth - 1] % 2 == 0;
    if (!item(&r, &major, &info, &number) || (key && major != PORTAL_TEXT)) return false;
    size_t remaining = (size_t)(r.end - r.at), items = major == PORTAL_MAP ? 2 : 1;
    if (major == PORTAL_UINT || major == PORTAL_NEGATIVE) {
      if (major == PORTAL_NEGATIVE) put(w, "-", 1);
      digits_out(w, number, major == PORTAL_NEGATIVE);
    } else if (major == PORTAL_BYTES || major == PORTAL_TEXT) {
      portal_bytes bytes = { r.at, number <= remaining ? (size_t)number : 0 };
      if (number > remaining || (major == PORTAL_TEXT ? !string_out(w, bytes) : depth == VALUE_DEPTH)) return false; // a byte string is one more array
      for (size_t i = 0; major == PORTAL_BYTES && i < bytes.length; i++) {
        put(w, i ? "," : "[", 1);
        digits_out(w, bytes.at[i], false);
      }
      if (major == PORTAL_BYTES) put(w, bytes.length ? "]" : "[]", bytes.length ? 1 : 2);
      r.at += bytes.length;
    } else if (major == PORTAL_LIST || major == PORTAL_MAP) {
      if (depth == VALUE_DEPTH || number > remaining / items) return false; // every item takes at least one byte
      put(w, major == PORTAL_LIST ? "[" : "{", 1);
      if (number) {
        items_left[depth] = (size_t)number * items;
        if (major == PORTAL_MAP) maps[depth / 8] = (uint8_t)(maps[depth / 8] | 1u << depth % 8);
        else maps[depth / 8] = (uint8_t)(maps[depth / 8] & ~(1u << depth % 8));
        depth++;
        continue;
      }
      put(w, major == PORTAL_LIST ? "]" : "}", 1);
    } else if (major == PORTAL_SIMPLE && info >= PORTAL_FALSE && info <= 22) {
      put_text(w, info == PORTAL_FALSE ? "false" : info == PORTAL_TRUE ? "true" : "null");
    } else if (major == PORTAL_SIMPLE && info >= 25 && info <= 27) {
      if (real_of(info, number, &real)) real_text(w, real);
      else put_text(w, "null");
    } else {
      return false; // a tag, undefined, or another simple value
    }
    for (; depth; depth--) { // the item is complete, and so is each list and map that it completes
      bool map = maps[(depth - 1) / 8] >> (depth - 1) % 8 & 1;
      if (--items_left[depth - 1]) {
        put(w, map && items_left[depth - 1] % 2 ? ":" : ",", 1);
        break;
      }
      put(w, map ? "}" : "]", 1);
    }
    if (!depth) return r.at == r.end; // nothing may be left over after the value
  }
}

// Writes an error: its code as a string, failed for a code that is not one of the five, and its message, which is
// omitted if the bytes carry none or if it is not valid UTF-8.
static void error_out(portal_writer *w, uint32_t code, portal_bytes message) {
  static const char *const codes[] = { "failed", "denied", "unknown", "failed", "gone", "timeout" };
  portal_writer check = { NULL, 0, 0 };
  put_text(w, "{\"code\":\"");
  put_text(w, codes[code <= PORTAL_TIMEOUT ? code : PORTAL_FAILED]);
  put_text(w, "\"");
  if (message.at && string_out(&check, message)) {
    put_text(w, ",\"message\":");
    string_out(w, message);
  }
  put_text(w, "}");
}

bool portal_frame_to_json(portal_bytes frame, portal_writer *text) {
  portal_reader r = portal_reader_of(frame);
  portal_piece piece = { 0 };
  if (!portal_cbor_unpack(&r, &piece, NULL)) return false;
  put_text(text, "{\"from\":");
  string_out(text, piece.from); // an id: visible ASCII
  put_text(text, ",\"to\":");
  string_out(text, piece.to);
  if (piece.kind == PORTAL_PIECE_ENDED) { // as the core reads it, whole or not
    put_text(text, ",\"error\":");
    error_out(text, piece.code, piece.body);
    put_text(text, "}");
    return true;
  }
  uint32_t count = piece.count, entries = 0;
  if (!piece.whole) return false; // also a frame of another version
  put_text(text, ",\"sync\":");
  digits_out(text, piece.sync, false);
  put_text(text, ",\"queue\":[");
  for (; portal_cbor_unpack(&r, &piece, NULL); entries++) {
    portal_writer check = { NULL, 0, 0 };
    bool call = piece.kind == PORTAL_PIECE_CALL, body = piece.body.at != NULL;
    if (!piece.whole) return false;
    put_text(text, entries ? ",{\"index\":" : "{\"index\":");
    digits_out(text, piece.index, false);
    put_text(text, call ? ",\"call\":" : ",\"reply\":");
    if (call && !string_out(text, piece.name)) return false;
    if (!call) digits_out(text, piece.reply, false);
    if (call && body) {
      put_text(text, ",\"payload\":");
      if (!value_out(text, piece.body)) return false;
    } else if (!call && (piece.code || (body && !value_out(&check, piece.body)))) {
      put_text(text, ",\"error\":"); // a value with no JSON form cannot be carried in a frame: failed
      error_out(text, piece.code ? piece.code : PORTAL_FAILED, piece.code ? piece.body : portal_bytes_of("the value has no JSON form"));
    } else if (!call && body) {
      put_text(text, ",\"payload\":");
      value_out(text, piece.body);
    }
    put_text(text, "}");
  }
  put_text(text, "]}");
  return entries == count;
}

bool portal_value_to_json(portal_bytes value, portal_writer *text) {
  return value_out(text, value);
}
