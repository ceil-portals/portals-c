// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Tests the JSON packager, portals_json.c. Part 1 tests values in both directions, with the edge cases: the largest and
// smallest integers, floats, every escape, surrogates, nesting, and values that have no JSON form. Part 2 tests frames
// in both directions, with every part that cannot be read. Part 3 runs the paradigm's test cases, from the file named
// by the single argument, the paradigm's examples.txt: each valid frame is converted to text and back to the same
// bytes, and no frame of another version and no drop case converts to text; the valid frames that this file holds as
// text must convert to exactly their bytes. Part 4 tests the rules, frames of another version, and payloads that cannot
// be converted, through a core: text frames converted for portal_arrive, and the frames that the core sends converted
// back. Part 5 tests the two size bounds of portals_json.h. Part 6 is a deterministic fuzz test.
//
// Every conversion here runs four times: with a capacity of 0, with exactly the capacity its result needs, with half of
// that, and with spare capacity. Each must count the same length, and the result must be within the bound.
#include "portals_json.h"
#include <float.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static int checks, failed;
static void check(const char *name, bool ok) {
  checks++;
  failed += !ok;
  printf("  %s  %s\n", ok ? "ok  " : "FAIL", name);
}

// ── conversions, counted ─────────────────────────────────────────────────────

typedef bool (*conversion)(portal_bytes from, portal_writer *into);

static int mismatches; // conversions that counted a different length at another capacity, or exceeded the bound

// Converts `original` into `into`, which holds `size` bytes, and returns the result, or PORTAL_NONE if the function
// returned false. The input is copied to a heap buffer of exactly its size, and the buffers of the exact capacity and
// of half of it are allocated too, so the sanitizer reports a read or a write past any of them.
static portal_bytes convert_checked(conversion convert, portal_bytes original, uint8_t *into, size_t size) {
  bool text = convert == portal_json_to_frame || convert == portal_json_to_value;
  size_t bound = text ? PORTAL_JSON_FRAME_SIZE(original.length) : PORTAL_JSON_TEXT_SIZE(original.length);
  uint8_t *copy = original.length ? malloc(original.length) : NULL;
  portal_bytes from = copy ? (portal_bytes){ copy, original.length } : original;
  if (copy) memcpy(copy, original.at, original.length);
  portal_writer counting = { NULL, 0, 0 };
  bool ok = convert(from, &counting);
  uint8_t *exact_bytes = malloc(counting.length ? counting.length : 1), *half_bytes = malloc(counting.length / 2 ? counting.length / 2 : 1);
  portal_writer exact = { exact_bytes, counting.length, 0 }, half = { half_bytes, counting.length / 2, 0 }, buffer = { into, size, 0 };
  bool same = convert(from, &exact) == ok && convert(from, &half) == ok && convert(from, &buffer) == ok;
  same = same && exact.length == counting.length && half.length == counting.length && buffer.length == counting.length;
  if (!exact_bytes || !half_bytes || !same || (ok && counting.length > bound) || (ok && buffer.length <= size && memcmp(exact_bytes, into, buffer.length)))
    mismatches++;
  free(exact_bytes);
  free(half_bytes);
  free(copy);
  return ok && buffer.length <= size ? (portal_bytes){ into, buffer.length } : PORTAL_NONE;
}

static uint8_t result[1 << 16];

static portal_bytes convert_text(conversion convert, const char *text) {
  return convert_checked(convert, portal_bytes_of(text), result, sizeof result);
}

// ── hex ──────────────────────────────────────────────────────────────────────

static int nibble(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// Reads lower-case hex into `bytes`, which holds `size` of them. Returns the bytes, or PORTAL_NONE if it is not hex.
static portal_bytes unhex(const char *hex, uint8_t *bytes, size_t size) {
  size_t length = strlen(hex) / 2;
  if (strlen(hex) % 2 || length > size) return PORTAL_NONE;
  for (size_t i = 0; i < length; i++) {
    int high = nibble(hex[2 * i]), low = nibble(hex[2 * i + 1]);
    if (high < 0 || low < 0) return PORTAL_NONE;
    bytes[i] = (uint8_t)(high << 4 | low);
  }
  return (portal_bytes){ bytes, length };
}

static bool same_bytes(portal_bytes one, portal_bytes other) {
  return one.at && other.at && one.length == other.length && !memcmp(one.at, other.at, one.length);
}

static bool same_text(portal_bytes bytes, const char *text) {
  return bytes.at && bytes.length == strlen(text) && !memcmp(bytes.at, text, bytes.length);
}

static void show(const char *what, portal_bytes bytes, bool hex) {
  printf("        %s: ", what);
  if (!bytes.at) printf("(false)");
  for (size_t i = 0; bytes.at && i < bytes.length; i++) printf(hex ? "%02x" : "%c", bytes.at[i]);
  printf("\n");
}

// A 64-bit float, as CBOR.
static portal_bytes float_bytes(double real, uint8_t *buffer) {
  uint64_t bits;
  memcpy(&bits, &real, sizeof bits);
  buffer[0] = 0xfb;
  for (size_t i = 1; i < 9; i++) buffer[i] = (uint8_t)(bits >> 8 * (8 - i));
  return (portal_bytes){ buffer, 9 };
}

// ── part 1: values ───────────────────────────────────────────────────────────

// Text to bytes: the expected bytes in hex, or NULL if the text cannot be converted.
static const struct {
  const char *text, *hex;
} text_cases[] = {
  { "0", "00" }, { "-1", "20" }, { "23", "17" }, { "24", "1818" }, { "-24", "37" }, { "-25", "3818" },
  { "4294967295", "1affffffff" }, { "4294967296", "1b0000000100000000" }, { "9007199254740992", "1b0020000000000000" },
  { "18446744073709551615", "1bffffffffffffffff" }, { "-18446744073709551616", "3bffffffffffffffff" },
  { "-4294967296", "3affffffff" }, { "-0", "00" }, { "-0.0", "00" }, { "0e5", "00" }, { "1.0", "01" }, { "1e0", "01" },
  { "1E2", "1864" }, { "1e+2", "1864" }, { "2.5e1", "1819" }, { "1e19", "1b8ac7230489e80000" },
  { "-18446744073709551617", "3bffffffffffffffff" },           // read as a 64-bit float, which is -2^64
  { "18446744073709551616", "fb43f0000000000000" },            // 2^64 is beyond the integers: a 64-bit float
  { "1.5", "fb3ff8000000000000" }, { "-1.5", "fbbff8000000000000" }, { "1e400", NULL }, { "-1e400", NULL },
  { "1e-400", "00" }, { "0.1", "fb3fb999999999999a" }, { "100000000000000000000000000000000000000000000000000.5", "fb4a511b0ec57e649a" },
  { "true", "f5" }, { "false", "f4" }, { "null", "f6" }, { "\"\"", "60" }, { "[]", "80" }, { "{}", "a0" },
  { "\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"", "68225c2f080c0a0d09" },      // every escape
  { "\"\\u0000\\u001f\\u00e9\\u20ac\"", "6700" "1f" "c3a9" "e282ac" },  // escapes of 1, 2 and 3 bytes
  { "\"\\ud83d\\ude00\"", "64f09f9880" },                      // a surrogate pair: one 4-byte character
  { "\"\xf0\x9f\x98\x80\"", "64f09f9880" },                    // the same character, raw
  { "\"\\ud83d\"", "63efbfbd" }, { "\"\\ude00x\"", "64efbfbd78" }, { "\"\\ud83d\\u0041\"", "64efbfbd41" }, // unpaired
  { "\"\\ud83d\\ud83d\\ude00\"", "67efbfbdf09f9880" },
  { " [ 1 , \"a\" , { \"k\" : null } ]\r\n\t", "83016161a1616bf6" }, // whitespace everywhere it is allowed
  { "{\"a\":1,\"a\":2}", "a2616101616102" },                   // a payload keeps every member
  { "[1,[2,[3]]]", "8201820281" "03" },
  // Not JSON.
  { "", NULL }, { " ", NULL }, { "[1,]", NULL }, { "[1 2]", NULL }, { "{\"a\"}", NULL }, { "{\"a\":1,}", NULL }, { "{1:2}", NULL },
  { "01", NULL }, { "1.", NULL }, { ".5", NULL }, { "+1", NULL }, { "1e", NULL }, { "-", NULL }, { "0x1", NULL }, { "NaN", NULL },
  { "nul", NULL }, { "True", NULL }, { "\"a", NULL }, { "\"\\x\"", NULL }, { "\"\\u12\"", NULL }, { "\"\x01\"", NULL },
  { "\"\xff\"", NULL }, { "\"\xc0\x80\"", NULL }, { "\"\xed\xa0\x80\"", NULL }, { "\"\xf4\x90\x80\x80\"", NULL },
  { "\xef\xbb\xbf" "1", NULL }, { "1 2", NULL }, { "[", NULL }, { "]", NULL }, { "{\"a\":1]", NULL }, { "[1}", NULL },
};

// Bytes to text: the expected text, or NULL if the value has no JSON form.
static const struct {
  const char *hex, *text;
} byte_cases[] = {
  { "00", "0" }, { "20", "-1" }, { "1bffffffffffffffff", "18446744073709551615" }, { "3bffffffffffffffff", "-18446744073709551616" },
  { "1b0000000100000000", "4294967296" }, { "1b0020000000000000", "9007199254740992" }, { "3a7fffffff", "-2147483648" },
  { "1b000000000000000a", "10" },                               // an integer of 9 bytes is still an integer
  { "fb3ff8000000000000", "1.5" }, { "f93e00", "1.5" }, { "fa3fc00000", "1.5" }, { "fa3dcccccd", "0.10000000149011612" },
  { "fb8000000000000000", "0" }, { "f98000", "0" }, { "f90001", "5.960464477539063e-8" }, { "f9bc00", "-1" },
  { "f97bff", "65504" }, { "f90400", "0.00006103515625" }, { "fb0000000000000001", "5e-324" },
  { "fb7ff8000000000000", "null" }, { "f97c00", "null" }, { "f9fc00", "null" }, { "f97e00", "null" }, { "fa7f800000", "null" },
  { "f5", "true" }, { "f4", "false" }, { "f6", "null" }, { "60", "\"\"" }, { "80", "[]" }, { "a0", "{}" }, { "40", "[]" },
  { "4301" "02ff", "[1,2,255]" },                               // a byte string, as an array of its bytes
  { "6a225c080c0a0d09011f7f", "\"\\\"\\\\\\b\\f\\n\\r\\t\\u0001\\u001f\x7f\"" }, // every escape, and the byte 0x7f as itself
  { "64f09f9880", "\"\xf0\x9f\x98\x80\"" }, { "62c3a9", "\"\xc3\xa9\"" },
  { "a2616101616102", "{\"a\":1,\"a\":2}" }, { "a1616183010203", "{\"a\":[1,2,3]}" }, { "83a0a161618080", "[{},{\"a\":[]},[]]" },
  { "9b000000000000000100", "[0]" },                            // a list of one item, whose length takes 9 bytes
  // No JSON form.
  { "", NULL }, { "62c328", NULL }, { "61ff", NULL }, { "63eda080", NULL }, { "a10102", NULL }, { "a1f601", NULL }, { "c100", NULL },
  { "f7", NULL }, { "f820", NULL }, { "e0", NULL }, { "f3", NULL }, { "5f40ff", NULL }, { "7f60ff", NULL }, { "9fff", NULL },
  { "bfff", NULL }, { "ff", NULL }, { "0000", NULL }, { "18", NULL }, { "1c", NULL }, { "fc", NULL }, { "62", NULL }, { "8201", NULL },
  { "a161", NULL }, { "d9d9f700", NULL },
};

// 64-bit floats as text, and the text of a float as bytes: the shortest decimal, in the format that JavaScript uses.
static const struct {
  double real;
  const char *text;
} float_cases[] = {
  { 1.5, "1.5" }, { -1.5, "-1.5" }, { 0.1, "0.1" }, { 1e300, "1e+300" }, { 1e-7, "1e-7" }, { 1.5e-7, "1.5e-7" }, { 1e21, "1e+21" },
  { 1e20, "100000000000000000000" }, { 0.000001, "0.000001" }, { 0.000123, "0.000123" }, { 123.456, "123.456" },
  { 1e15 + 0.5, "1000000000000000.5" }, { 4.35, "4.35" }, { 5e-324, "5e-324" }, { DBL_MAX, "1.7976931348623157e+308" },
  { 2.2250738585072014e-308, "2.2250738585072014e-308" }, { -1.25e-300, "-1.25e-300" }, { 1.0 / 3, "0.3333333333333333" },
};

// A fixed sequence of pseudo-random numbers (splitmix64), the same in every run.
static uint64_t seed = 0x5eed;
static uint64_t random64(void) {
  uint64_t z = (seed += 0x9e3779b97f4a7c15);
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9;
  z = (z ^ z >> 27) * 0x94d049bb133111eb;
  return z ^ z >> 31;
}

// Returns whether a decimal of `digits` significant digits reads back as `real`: the nearest one, or the one next
// to it on either side. No other decimal of that many digits is nearer.
static bool round_trips_with(double real, int digits) {
  char text[48], candidate[48];
  snprintf(text, sizeof text, "%.*e", digits - 1, real);
  size_t count = 1;
  const char *at = text;
  candidate[0] = '0'; // room for a carry
  for (; *at && *at != 'e'; at++)
    if (*at >= '0' && *at <= '9') candidate[count++] = *at;
  long exponent = strtol(at + 1, NULL, 10) - (long)count + 2;
  for (int step = -1; step <= 1; step++) {
    char digits_now[48];
    memcpy(digits_now, candidate, count);
    for (size_t i = count; step && i-- > 0;) { // add the step to the last digit, and carry
      int d = digits_now[i] - '0' + step;
      digits_now[i] = (char)('0' + (d + 10) % 10);
      if (d >= 0 && d <= 9) break;
    }
    snprintf(digits_now + count, sizeof digits_now - count, "e%ld", exponent);
    if (strtod(digits_now, NULL) == real) return true;
  }
  return false;
}

// Returns whether the text of a 64-bit float reads back as the float, and no decimal with fewer digits does.
static bool is_shortest(double real) {
  uint8_t buffer[9];
  char copy[40], *end;
  portal_bytes text = convert_checked(portal_value_to_json, float_bytes(real, buffer), result, sizeof result);
  if (!text.at || text.length >= sizeof copy) return false;
  memcpy(copy, text.at, text.length);
  copy[text.length] = 0;
  if (strtod(copy, &end) != real || *end) return false;
  int digits = 0, zeros = 0; // the significant digits: no leading or trailing zeros
  for (const char *at = copy; *at && *at != 'e'; at++) {
    if (*at < '0' || *at > '9' || (*at == '0' && !digits)) continue;
    zeros = *at == '0' ? zeros + 1 : 0;
    digits++;
  }
  digits -= zeros;
  return digits <= 1 || !round_trips_with(real, digits - 1);
}

static void values(void) {
  uint8_t buffer[64];
  int failures = 0;
  for (size_t i = 0; i < sizeof text_cases / sizeof *text_cases; i++) {
    portal_bytes got = convert_text(portal_json_to_value, text_cases[i].text);
    portal_bytes want = text_cases[i].hex ? unhex(text_cases[i].hex, buffer, sizeof buffer) : PORTAL_NONE;
    if (want.at ? same_bytes(got, want) : !got.at) continue;
    failures++;
    printf("        text %s\n", text_cases[i].text);
    show("bytes", got, true);
  }
  check("values from text: integers at the limits of their range, floats, -0, every escape, paired and unpaired "
        "surrogates, whitespace, and text that is not JSON or cannot be converted",
        !failures);
  failures = 0;
  for (size_t i = 0; i < sizeof byte_cases / sizeof *byte_cases; i++) {
    portal_bytes bytes = unhex(byte_cases[i].hex, buffer, sizeof buffer);
    portal_bytes got = convert_checked(portal_value_to_json, bytes, result, sizeof result);
    if (byte_cases[i].text ? same_text(got, byte_cases[i].text) : !got.at) continue;
    failures++;
    printf("        bytes %s\n", byte_cases[i].hex);
    show("text", got, false);
  }
  check("values as text: integers of any size, floats of 16, 32 and 64 bits as the shortest decimal, NaN and "
        "infinities as null, every escape, a byte string, and values that have no JSON form",
        !failures);
  failures = 0;
  for (size_t i = 0; i < sizeof float_cases / sizeof *float_cases; i++) {
    portal_bytes bytes = float_bytes(float_cases[i].real, buffer);
    portal_bytes text = convert_checked(portal_value_to_json, bytes, result, sizeof result);
    bool right = same_text(text, float_cases[i].text);
    right = right && same_bytes(convert_text(portal_json_to_value, float_cases[i].text), bytes);
    if (right) continue;
    failures++;
    printf("        %s\n", float_cases[i].text);
    show("text", text, false);
  }
  check("64-bit floats as the shortest decimal, written the way JavaScript writes them, and that text converted back to the same float",
        !failures);
  bool all = true;
  for (int power = -1074; power <= 1023; power++) { // every power of two, where a float has a smaller gap below it
    double real = 1;
    for (int i = power; i > 0; i--) real *= 2;
    for (int i = power; i < 0; i++) real /= 2;
    all = all && is_shortest(real);
  }
  for (int i = 0; i < 20000; i++) {
    uint64_t bits = random64();
    double real;
    memcpy(&real, &bits, sizeof real);
    if (real == real && real <= DBL_MAX && real >= -DBL_MAX) all = all && is_shortest(real);
  }
  check("every power of two and 20,000 other floats: the text reads back as the same float, and no decimal of fewer "
        "digits does",
        all);
  char deep[2 * 65 + 1];
  memset(deep, '[', 65), memset(deep + 65, ']', 65), deep[130] = 0;
  bool rejected = !convert_text(portal_json_to_value, deep).at; // 65 levels
  deep[64] = deep[65] = ' ';                                     // 64 levels: the innermost array is [  ]
  portal_bytes nested = convert_text(portal_json_to_value, deep);
  check("arrays nested 64 deep are converted, and 65 deep are not",
        rejected && nested.length == 64 && nested.at[0] == 0x81 && nested.at[62] == 0x81 && nested.at[63] == 0x80);
  uint8_t lists[66];
  memset(lists, 0x81, sizeof lists);
  lists[63] = 0x80;
  portal_bytes text64 = convert_checked(portal_value_to_json, (portal_bytes){ lists, 64 }, result, sizeof result);
  lists[63] = 0x81, lists[64] = 0x80;
  check("lists nested 64 deep have a JSON form, and 65 deep have none",
        text64.length == 128 && text64.at[63] == '[' && text64.at[64] == ']' &&
          !convert_checked(portal_value_to_json, (portal_bytes){ lists, 65 }, result, sizeof result).at);
}

// ── part 2: frames ───────────────────────────────────────────────────────────

#define A1 "626131"             // the text string "a1"
#define SENSOR "6673656e736f72" // the text string "sensor"
#define HEAD "{\"from\":\"a1\",\"to\":\"sensor\","
#define QUEUE(entries) HEAD "\"sync\":5,\"queue\":[" entries "]}"
#define QUEUE_BYTES(count, entries) "8500" A1 SENSOR "05" count entries
#define ENDED(error) "{\"from\":\"sensor\",\"to\":\"a1\",\"error\":" error "}"

// Text to a frame: the expected bytes in hex, or NULL if the text is not a frame.
static const struct {
  const char *text, *hex;
} frame_text_cases[] = {
  { HEAD "\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}", "8500" A1 SENSOR "00" "81" "49" "8201" "6640656e746572" },
  { " {\r\n \"from\" : \"a1\" , \"to\":\"sensor\",\t\"sync\" : 5 , \"queue\" : [ ] } ", QUEUE_BYTES("80", "") },
  { "{\"from\":\"\\u0061\\u0031\",\"to\":\"sensor\",\"sync\":5,\"queue\":[]}", QUEUE_BYTES("80", "") }, // an id with escapes
  { "{\"from\":\"x\",\"from\":\"a1\",\"to\":\"sensor\",\"sync\":1,\"sync\":5,\"queue\":7,\"queue\":[]}", QUEUE_BYTES("80", "") },
  { HEAD "\"sync\":5,\"queue\":[{\"index\":2,\"call\":\"a\",\"trace\":[1,{\"x\":2}]}],\"trace\":\"abc\"}", QUEUE_BYTES("81", "4482026161") },
  { HEAD "\"sync\":4294967295,\"queue\":[]}", "8500" A1 SENSOR "1affffffff" "80" },
  { HEAD "\"sync\":5e0,\"queue\":[]}", QUEUE_BYTES("80", "") }, { HEAD "\"sync\":5.0,\"queue\":[]}", QUEUE_BYTES("80", "") },
  { HEAD "\"sync\":-0,\"queue\":[]}", "8500" A1 SENSOR "00" "80" },
  // A head that cannot be read.
  { HEAD "\"queue\":[]}", "8400" A1 SENSOR "f6" }, { HEAD "\"sync\":\"5\",\"queue\":[]}", "8400" A1 SENSOR "f6" },
  { HEAD "\"sync\":-1,\"queue\":[]}", "8400" A1 SENSOR "f6" }, { HEAD "\"sync\":1.5,\"queue\":[]}", "8400" A1 SENSOR "f6" },
  { HEAD "\"sync\":4294967296,\"queue\":[]}", "8400" A1 SENSOR "f6" }, { HEAD "\"sync\":null,\"queue\":[]}", "8400" A1 SENSOR "f6" },
  { HEAD "\"sync\":5,\"queue\":{}}", QUEUE_BYTES("f6", "") }, { HEAD "\"sync\":5,\"queue\":null}", QUEUE_BYTES("f6", "") },
  { HEAD "\"sync\":5,\"queue\":\"[]\"}", QUEUE_BYTES("f6", "") },
  // Entries that cannot be read.
  { QUEUE("1"), QUEUE_BYTES("81", "4281f6") }, { QUEUE("{}"), QUEUE_BYTES("81", "4281f6") },
  { QUEUE("{\"index\":-1,\"call\":\"a\"}"), QUEUE_BYTES("81", "4281f6") }, { QUEUE("{\"index\":1.5,\"call\":\"a\"}"), QUEUE_BYTES("81", "4281f6") },
  { QUEUE("{\"index\":\"2\",\"call\":\"a\"}"), QUEUE_BYTES("81", "4281f6") },
  { QUEUE("{\"index\":4294967296,\"call\":\"a\"}"), QUEUE_BYTES("81", "4281f6") },
  { QUEUE("{\"index\":0,\"call\":\"a\"}"), QUEUE_BYTES("81", "4482006161") }, // 0 passes through: the core decides
  { QUEUE("{\"index\":2,\"call\":\"a\",\"reply\":1}"), QUEUE_BYTES("81", "438202f6") }, { QUEUE("{\"index\":2}"), QUEUE_BYTES("81", "438202f6") },
  { QUEUE("{\"index\":2,\"call\":\"\"}"), QUEUE_BYTES("81", "438202f6") }, { QUEUE("{\"index\":2,\"call\":5}"), QUEUE_BYTES("81", "438202f6") },
  { QUEUE("{\"index\":2,\"reply\":-1}"), QUEUE_BYTES("81", "438202f6") }, { QUEUE("{\"index\":2,\"reply\":\"1\"}"), QUEUE_BYTES("81", "438202f6") },
  { QUEUE("{\"index\":2,\"call\":\"a\",\"error\":{\"code\":\"failed\"}}"), QUEUE_BYTES("81", "4583026161f6") },
  { QUEUE("{\"index\":2,\"reply\":1,\"payload\":5,\"error\":{\"code\":\"failed\"}}"), QUEUE_BYTES("81", "44830201f6") },
  { QUEUE("{\"index\":2,\"reply\":1,\"error\":\"failed\"}"), QUEUE_BYTES("81", "44830201f6") },
  { QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"message\":\"m\"}}"), QUEUE_BYTES("81", "44830201f6") },
  { QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":3}}"), QUEUE_BYTES("81", "44830201f6") },
  { QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"gone\",\"message\":5}}"), QUEUE_BYTES("81", "4584020104f6") },
  // Entries that can be read.
  { QUEUE("{\"index\":2,\"call\":\"a\",\"payload\":[1]}"), QUEUE_BYTES("81", "47830261614281" "01") },
  { QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"busy\"}}"), QUEUE_BYTES("81", "4483020103") }, // a code it does not know: failed
  { QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"unknown\",\"message\":\"no\"}}"), QUEUE_BYTES("81", "4784020102626e6f") },
  { QUEUE("{\"index\":2,\"reply\":1,\"payload\":null}"), QUEUE_BYTES("81", "468402010041f6") }, // the value null
  { QUEUE("{\"index\":2,\"reply\":1}"), QUEUE_BYTES("81", "4483020100") },                   // nothing
  { QUEUE("{\"index\":2,\"call\":\"a\",\"payload\":1e400}"), QUEUE_BYTES("81", "468302616141ff") }, // a payload that cannot be converted
  { QUEUE("{\"index\":2,\"reply\":1,\"payload\":[-1e400]}"), QUEUE_BYTES("81", "468402010041ff") },
  { QUEUE("{\"index\":2,\"call\":\"a\"},7,{\"index\":3,\"call\":\"a\"}"), QUEUE_BYTES("83", "4482026161" "4281f6" "4482036161") },
  // The ended frame.
  { ENDED("{\"code\":\"gone\"}"), "8403" SENSOR A1 "04" }, { ENDED("{\"code\":\"gone\",\"message\":\"left\",\"x\":1}"), "8503" SENSOR A1 "04646c656674" },
  { ENDED("{\"code\":\"busy\",\"message\":\"later\"}"), "8503" SENSOR A1 "03656c61746572" }, { ENDED("5"), "8403" SENSOR A1 "f6" },
  { ENDED("{}"), "8403" SENSOR A1 "f6" }, { ENDED("{\"code\":4}"), "8403" SENSOR A1 "f6" }, { ENDED("null"), "8403" SENSOR A1 "f6" },
  { ENDED("{\"code\":\"gone\",\"message\":1}"), "8503" SENSOR A1 "04f6" },
  // In an entry and in an error, the key `v` of a frame of another version is an unknown key, and so is `V` anywhere.
  { QUEUE("{\"index\":2,\"call\":\"a\",\"v\":2}"), QUEUE_BYTES("81", "4482026161") }, { ENDED("{\"code\":\"gone\",\"v\":2}"), "8403" SENSOR A1 "04" },
  { HEAD "\"V\":2,\"sync\":5,\"queue\":[]}", QUEUE_BYTES("80", "") },
  // Not a frame (rule 13).
  { "[]", NULL }, { "5", NULL }, { "{}", NULL }, { "{\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL },
  { "{\"from\":5,\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL }, { "{\"from\":\"\",\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL },
  { "{\"from\":\"3a1aa6e2-3fe5-4021-952a-98d812f8c338x\",\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL },
  { "{\"from\":\"a 1\",\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL }, { "{\"from\":\"a1\",\"to\":\"sens\xc3\xb6r\",\"sync\":0,\"queue\":[]}", NULL },
  { "{\"from\":\"\\u0000\",\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL }, { "{\"from\":\"a1\",\"to\":\"sensor\"}", NULL },
  { HEAD "\"sync\":0,\"queue\":[],\"error\":null}", NULL }, { HEAD "\"sync\":0,\"queue\":[]", NULL }, { "", NULL },
  { "{\"v\":2,\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL }, { "{\"v\":2,\"from\":\"\",\"to\":\"sensor\",\"sync\":0,\"queue\":[]}", NULL },
  { "{\"v\":2,\"from\":\"a1\",\"to\":5,\"error\":{\"code\":\"gone\"}}", NULL },
};

// Frames of another version, from "a1" to "sensor" (rule 20): the key `v` has any value, and only the ids are read.
static const char *const other_version_texts[] = {
  "{\"v\":2,\"from\":\"a1\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}", HEAD "\"error\":{\"code\":\"gone\"},\"v\":2}",
  HEAD "\"v\":1}", HEAD "\"v\":null}", HEAD "\"v\":\"2\"}", HEAD "\"v\":{\"from\":5}}", HEAD "\"v\":2,\"v\":null}", HEAD "\"\\u0076\":2}",
  HEAD "\"v\":2,\"sync\":\"5\",\"queue\":7,\"error\":7}",
};
#define OTHER_VERSION "8309" A1 SENSOR // [9, "a1", "sensor"]

// A frame to text: the expected text, or NULL if the function returns false.
static const struct {
  const char *hex, *text;
} frame_byte_cases[] = {
  { "8403" SENSOR A1 "00", ENDED("{\"code\":\"failed\"}") }, { "8303" SENSOR A1, ENDED("{\"code\":\"failed\"}") },
  { "8403" SENSOR A1 "09", ENDED("{\"code\":\"failed\"}") }, { "8403" SENSOR A1 "f6", ENDED("{\"code\":\"failed\"}") },
  { "8503" SENSOR A1 "044100", ENDED("{\"code\":\"gone\"}") }, { "8503" SENSOR A1 "0461ff", ENDED("{\"code\":\"gone\"}") },
  { "8603" SENSOR A1 "02626e6f05", ENDED("{\"code\":\"unknown\",\"message\":\"no\"}") },
  { "8500" A1 SENSOR "05" "81" "4784020107626e6f", QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"failed\",\"message\":\"no\"}}") },
  { "8500" A1 SENSOR "05" "81" "468402010041f7",
    QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"failed\",\"message\":\"the value has no JSON form\"}}") },
  { "8500" A1 SENSOR "05" "81" "458402010040",
    QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"failed\",\"message\":\"the value has no JSON form\"}}") },
  { "8500" A1 SENSOR "05" "81" "47840201004200" "00",
    QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"failed\",\"message\":\"the value has no JSON form\"}}") },
  { "8600" A1 SENSOR "05" "81" "4482026161" "05", QUEUE("{\"index\":2,\"call\":\"a\"}") }, // items after the queue
  { "8500" A1 SENSOR "05" "81" "47840261614101" "09", QUEUE("{\"index\":2,\"call\":\"a\",\"payload\":1}") },
  { "8500" A1 SENSOR "05" "82" "43820060" "4483000000", QUEUE("{\"index\":0,\"call\":\"\"},{\"index\":0,\"reply\":0}") },
  { "850063" "61225c" SENSOR "05" "80", "{\"from\":\"a\\\"\\\\\",\"to\":\"sensor\",\"sync\":5,\"queue\":[]}" },
  { "8500" A1 SENSOR "05" "81" "4683026161" "41f7", NULL }, // a call whose payload has no JSON form
  { "8500" A1 SENSOR "05" "81" "44820261ff", NULL },        // a call whose name is not UTF-8
  { "8400" A1 SENSOR "f6", NULL }, { "8500" A1 SENSOR "05" "f6", NULL }, { "8500" A1 SENSOR "05" "81" "438202f6", NULL },
  { "8500" A1 SENSOR "05" "82" "4482026161", NULL },       // two entries in the head, one in the frame
  { OTHER_VERSION, NULL }, { "8504" A1 SENSOR "05" "80", NULL }, // frames of another version
  { "", NULL }, { "f6", NULL }, { "8200626131", NULL },
};

static void frames(void) {
  uint8_t buffer[256];
  int failures = 0;
  for (size_t i = 0; i < sizeof frame_text_cases / sizeof *frame_text_cases; i++) {
    portal_bytes got = convert_text(portal_json_to_frame, frame_text_cases[i].text);
    portal_bytes want = frame_text_cases[i].hex ? unhex(frame_text_cases[i].hex, buffer, sizeof buffer) : PORTAL_NONE;
    if (want.at ? same_bytes(got, want) : !got.at) continue;
    failures++;
    printf("        text %s\n", frame_text_cases[i].text);
    show("bytes", got, true);
  }
  check("frames from text: every part that cannot be read becomes null at the position where the core cannot read it, a payload "
        "that cannot be converted becomes FF, unknown keys and codes, duplicate keys, and text that is not a frame",
        !failures);
  failures = 0;
  for (size_t i = 0; i < sizeof other_version_texts / sizeof *other_version_texts; i++) {
    portal_bytes got = convert_text(portal_json_to_frame, other_version_texts[i]);
    if (same_bytes(got, unhex(OTHER_VERSION, buffer, sizeof buffer))) continue;
    failures++;
    printf("        text %s\n", other_version_texts[i]);
    show("bytes", got, true);
  }
  check("frames of another version from text: a list of 9 and the two ids, for any value of the key `v`, and whatever else the text holds", !failures);
  failures = 0;
  for (size_t i = 0; i < sizeof frame_byte_cases / sizeof *frame_byte_cases; i++) {
    portal_bytes bytes = unhex(frame_byte_cases[i].hex, buffer, sizeof buffer);
    portal_bytes got = convert_checked(portal_frame_to_json, bytes, result, sizeof result);
    if (frame_byte_cases[i].text ? same_text(got, frame_byte_cases[i].text) : !got.at) continue;
    failures++;
    printf("        bytes %s\n", frame_byte_cases[i].hex);
    show("text", got, false);
  }
  check("frames as text: the ended frame as the core reads it, codes above 5, a reply whose payload has no JSON form, "
        "extra items after those that the layout defines, frames with a part that cannot be read, and frames of another version",
        !failures);
}

// ── part 3: the paradigm's test cases ────────────────────────────────────────

#define VISITOR "3a1aa6e2-3fe5-4021-952a-98d812f8c338"
#define FROM_VISITOR "{\"from\":\"" VISITOR "\",\"to\":\"sensor\","
#define FROM_SENSOR "{\"from\":\"sensor\",\"to\":\"" VISITOR "\","

// The valid frames of the paradigm's examples.json, as text, by the name of their test case. Each must convert to
// exactly the bytes of its test case in examples.txt, and those bytes must convert to the same text, or the text in
// `written`.
static const struct {
  const char *name, *text, *written;
} paradigm_texts[] = {
  { "the first frame of a connection: the visitor's id, and the call @enter",
    FROM_VISITOR "\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}", NULL },
  { "the reply to it: the visitor is admitted, and the host counts from a random number",
    FROM_SENSOR "\"sync\":1,\"queue\":[{\"index\":40961,\"reply\":1}]}", NULL },
  { "the visitor is rejected", FROM_SENSOR "\"error\":{\"code\":\"denied\",\"message\":\"\\\"@enter\\\" is not allowed\"}}", NULL },
  { "a call, whose sync acknowledges the host's reply", FROM_VISITOR "\"sync\":40961,\"queue\":[{\"index\":2,\"call\":\"read\"}]}", NULL },
  { "the reply to it", FROM_SENSOR "\"sync\":2,\"queue\":[{\"index\":40962,\"reply\":2,\"payload\":{\"celsius\":21}}]}", NULL },
  { "a call with a payload", FROM_VISITOR "\"sync\":40962,\"queue\":[{\"index\":3,\"call\":\"echo\",\"payload\":\"hello\"}]}", NULL },
  { "a reply that is an error",
    FROM_SENSOR "\"sync\":4,\"queue\":[{\"index\":40964,\"reply\":4,\"error\":{\"code\":\"unknown\",\"message\":\"no action \\\"watch\\\"\"}}]}",
    NULL },
  { "a reply that carries nothing", FROM_SENSOR "\"sync\":5,\"queue\":[{\"index\":40965,\"reply\":5}]}", NULL },
  { "a reply with the value null, which is not the same as nothing",
    FROM_SENSOR "\"sync\":6,\"queue\":[{\"index\":40966,\"reply\":6,\"payload\":null}]}", NULL },
  { "a frame with an empty queue, which carries only the sender's sync", FROM_VISITOR "\"sync\":40966,\"queue\":[]}", NULL },
  { "two unacknowledged entries: a reply, and a call to the visitor",
    FROM_SENSOR "\"sync\":7,\"queue\":[{\"index\":40967,\"reply\":7,\"payload\":1},{\"index\":40968,\"call\":\"name\"}]}", NULL },
  { "a queue that stops early: the sender has more entries, and sends its oldest two",
    FROM_VISITOR "\"sync\":40968,\"queue\":[{\"index\":8,\"call\":\"a\"},{\"index\":9,\"call\":\"b\"}]}", NULL },
  { "@describe, an entry like any other call", FROM_VISITOR "\"sync\":40968,\"queue\":[{\"index\":10,\"call\":\"@describe\"}]}", NULL },
  { "leaving", FROM_VISITOR "\"error\":{\"code\":\"gone\",\"message\":\"left\"}}", NULL },
  { "the ended frame: the host stopped exposing the name", FROM_SENSOR "\"error\":{\"code\":\"gone\",\"message\":\"closed\"}}", NULL },
  { "the ended frame: the sender does not know the connection. The message is omitted", FROM_SENSOR "\"error\":{\"code\":\"gone\"}}",
    NULL },
  { "the ended frame: the sender could not read something",
    FROM_VISITOR "\"error\":{\"code\":\"failed\",\"message\":\"entry 40969 cannot be read\"}}", NULL },
  { "an unknown key is ignored, and the bytes do not carry it", FROM_VISITOR "\"sync\":40968,\"queue\":[],\"trace\":\"abc\"}",
    FROM_VISITOR "\"sync\":40968,\"queue\":[]}" },
  { "ids at both edges of the range, ! and ~: the first frame of a connection",
    "{\"from\":\"!\",\"to\":\"~\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}", NULL },
};
static bool paradigm_seen[sizeof paradigm_texts / sizeof *paradigm_texts];
static uint8_t text_buffer[1 << 16], frame_buffer[1 << 16];

// Runs one line of examples.txt, `size` bytes at `line`: `valid <hex> <name>`, `other <hex> <name>` or
// `drop <hex> <name>`.
static void paradigm_case(const char *line, size_t size) {
  static char hex[8192];
  char title[8300];
  size_t kind = 0, end;
  while (kind < size && line[kind] != ' ') kind++;
  for (end = kind + 1; end < size && line[end] != ' ';) end++;
  bool valid = kind == 5 && !memcmp(line, "valid", 5), other = kind == 5 && !memcmp(line, "other", 5), drop = kind == 4 && !memcmp(line, "drop", 4);
  bool formed = (valid || other || drop) && end < size && end - kind - 1 < sizeof hex;
  if (formed) memcpy(hex, line + kind + 1, end - kind - 1), hex[end - kind - 1] = 0;
  portal_bytes bytes = formed ? unhex(hex, frame_buffer, sizeof frame_buffer) : PORTAL_NONE;
  const char *name = line + (formed ? end + 1 : 0);
  size_t name_size = formed ? size - end - 1 : size;
  snprintf(title, sizeof title, "%s %.*s", valid ? "valid" : other ? "other" : drop ? "drop" : "a line that is not a test case:", (int)name_size, name);
  if (!bytes.at) {
    check(title, false);
    return;
  }
  if (!valid) { // the core sends no frame of another version, so it has no text either
    check(title, !convert_checked(portal_frame_to_json, bytes, text_buffer, sizeof text_buffer).at);
    return;
  }
  portal_bytes text = convert_checked(portal_frame_to_json, bytes, text_buffer, sizeof text_buffer);
  bool ok = text.at && same_bytes(convert_checked(portal_json_to_frame, text, result, sizeof result), bytes);
  for (size_t i = 0; i < sizeof paradigm_texts / sizeof *paradigm_texts; i++) {
    if (strlen(paradigm_texts[i].name) != name_size || memcmp(paradigm_texts[i].name, name, name_size)) continue;
    paradigm_seen[i] = true;
    ok = ok && same_text(text, paradigm_texts[i].written ? paradigm_texts[i].written : paradigm_texts[i].text);
    ok = ok && same_bytes(convert_text(portal_json_to_frame, paradigm_texts[i].text), bytes);
  }
  check(title, ok);
}

// Runs every test case of examples.txt. Returns false if the file cannot be read, or if its first line that is neither
// empty nor a comment is not `frames 1`.
static bool paradigm(const char *path) {
  FILE *file = fopen(path, "rb");
  static char text[1 << 20];
  size_t length = file ? fread(text, 1, sizeof text, file) : 0;
  if (file) fclose(file);
  if (!length || length == sizeof text) {
    printf("cannot read the paradigm's test cases at %s (make test reads the paradigm's folder from PARADIGM)\n", path);
    return false;
  }
  bool has_version_line = false;
  for (size_t at = 0, end; at < length; at = end + 1) {
    for (end = at; end < length && text[end] != '\n';) end++;
    if (end == at || text[at] == '#') continue;
    if (!has_version_line) {
      has_version_line = end - at == 8 && !memcmp(text + at, "frames 1", 8);
      if (!has_version_line) break;
      continue;
    }
    paradigm_case(text + at, end - at);
  }
  if (!has_version_line) printf("%s: the first line that is neither empty nor a comment must be `frames 1`\n", path);
  bool all = true;
  for (size_t i = 0; i < sizeof paradigm_texts / sizeof *paradigm_texts; i++) all = all && paradigm_seen[i];
  check("every valid frame of examples.json that this test holds as text is a test case of examples.txt with the same name", has_version_line && all);
  return has_version_line;
}

// ── part 4: the rules through a core ─────────────────────────────────────────
// The test is the other side of each connection, and uses only text: each text frame is converted for portal_arrive,
// and each frame the core sends is converted back.

static char sent_frames[1 << 14]; // the frames the core sent since the last frame it received, as text, one per line
static size_t sent_length;
static struct {
  int opens, closes, calls, replies;
  portal_code closed, replied; // the code of the latest PORTAL_CLOSE and PORTAL_REPLY
  bool unreadable;             // every reader of the core fails on the payload of the latest PORTAL_CALL or PORTAL_REPLY
} events;

// Returns whether there is a payload, and every function of the core that reads a value fails on it.
static bool is_unreadable(portal_bytes payload) {
  portal_reader number = portal_reader_of(payload), truth = number;
  portal_read_int(&number), portal_read_bool(&truth);
  bool fails = payload.at && !number.at && !truth.at;
  for (uint8_t type = PORTAL_UINT; type <= PORTAL_SIMPLE; type++) {
    portal_reader item = portal_reader_of(payload), bytes = item;
    portal_read(&item, type), portal_read_bytes(&bytes, type);
    fails = fails && !item.at && !bytes.at;
  }
  return fails;
}

static void send_text(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  (void)link, (void)core;
  portal_bytes text = convert_checked(portal_frame_to_json, (portal_bytes){ frame, length }, text_buffer, sizeof text_buffer);
  if (!text.at) text = portal_bytes_of("(no text)");
  if (sent_length + text.length + 2 > sizeof sent_frames) return;
  if (sent_length) sent_frames[sent_length++] = '\n';
  memcpy(sent_frames + sent_length, text.at, text.length);
  sent_length += text.length;
  sent_frames[sent_length] = 0;
}

static uint32_t random_40960(void) { // the host counts from 40961, and a visitor's id is 0000000000000000
  return 40960;
}

static portal_code read_celsius(const portal_event *call, portal_writer *answer, const void *context) {
  (void)call, (void)context;
  portal_write(answer, PORTAL_MAP, 1);
  portal_write_text(answer, "celsius");
  portal_write(answer, PORTAL_UINT, 21);
  return PORTAL_OK;
}

static const portal_action sensor_actions[] = { { "read", read_celsius } };
static const portal_api text_api = { .etherSend = send_text, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                     .allow = portal_anyone, .random = random_40960, PORTAL_CBOR, PORTAL_OPERATIONS };
static portals_core host, visitor;

// Passes one frame of text to a core, as an ether whose medium carries text does, and returns the frames that the core
// sent, as text. The application ends each call that it gets with failed.
static const char *arrive(portals_core *core, const char *format, ...) {
  static char text[4096];
  va_list values;
  va_start(values, format);
  vsnprintf(text, sizeof text, format, values);
  va_end(values);
  sent_length = 0, sent_frames[0] = 0;
  memset(&events, 0, sizeof events);
  portal_bytes frame = convert_checked(portal_json_to_frame, portal_bytes_of(text), frame_buffer, sizeof frame_buffer);
  portal_arrival arrival = portal_arrive(1, 0, frame.at, frame.length);
  arrival.piece.only_responds = core == &host; // the host is a server over HTTP
  portal_event event;
  while (portal_next(core, &arrival, &event)) {
    events.opens += event.type == PORTAL_OPEN;
    if (event.type == PORTAL_CLOSE) events.closes++, events.closed = event.code;
    if (event.type == PORTAL_REPLY) events.replies++, events.replied = event.code;
    if (event.type == PORTAL_CALL) events.calls++, portal_fail(core, &event.ref, PORTAL_FAILED, NULL);
    if (event.type == PORTAL_REPLY || event.type == PORTAL_CALL) events.unreadable = is_unreadable(event.body);
  }
  portal_flush(core);
  return sent_frames;
}

static bool sent_frames_are(const char *format, ...) {
  char text[4096];
  va_list values;
  va_start(values, format);
  vsnprintf(text, sizeof text, format, values);
  va_end(values);
  if (!strcmp(sent_frames, text)) return true;
  printf("        sent:     %s\n        expected: %s\n", sent_frames, text);
  return false;
}

// A visitor `id` enters the host's sensor, and opens the connection with a call to read: the host's next entry is
// 40963, and the visitor's is 3.
static bool open_connection(const char *id) {
  arrive(&host, "{\"from\":\"%s\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}", id);
  arrive(&host, "{\"from\":\"%s\",\"to\":\"sensor\",\"sync\":40961,\"queue\":[{\"index\":2,\"call\":\"read\"}]}", id);
  return events.opens == 1;
}

static void rules(void) {
  host.api = &text_api;
  portal_expose(&host, "sensor", "A temperature sensor", PORTAL_ACTIONS(sensor_actions), NULL);
  const char *steps[][2] = {
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}",
      "{\"from\":\"sensor\",\"to\":\"3a1aa6e23fe54021\",\"sync\":1,\"queue\":[{\"index\":40961,\"reply\":1}]}" },
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}", // resent
      "{\"from\":\"sensor\",\"to\":\"3a1aa6e23fe54021\",\"sync\":1,\"queue\":[{\"index\":40961,\"reply\":1}]}" },
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":40961,\"queue\":[{\"index\":2,\"call\":\"@describe\"}]}",
      "{\"from\":\"sensor\",\"to\":\"3a1aa6e23fe54021\",\"sync\":2,\"queue\":[{\"index\":40962,\"reply\":2,\"payload\":{\"id\":\"sensor\","
      "\"description\":\"A temperature sensor\",\"actions\":{\"read\":{}}}}]}" },
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":40962,\"queue\":[{\"index\":3,\"call\":\"read\"}]}",
      "{\"from\":\"sensor\",\"to\":\"3a1aa6e23fe54021\",\"sync\":3,\"queue\":[{\"index\":40963,\"reply\":3,\"payload\":{\"celsius\":21}}]}" },
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":40962,\"queue\":[{\"index\":3,\"call\":\"read\"}]}", // resent, because its response was lost
      "{\"from\":\"sensor\",\"to\":\"3a1aa6e23fe54021\",\"sync\":3,\"queue\":[{\"index\":40963,\"reply\":3,\"payload\":{\"celsius\":21}}]}" },
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":40962,\"queue\":[]}", // a frame with no entry gets it too
      "{\"from\":\"sensor\",\"to\":\"3a1aa6e23fe54021\",\"sync\":3,\"queue\":[{\"index\":40963,\"reply\":3,\"payload\":{\"celsius\":21}}]}" },
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":40963,\"queue\":[]}", "" }, // the host has nothing to send
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":40963,\"queue\":[]}", "" }, // resent
    { "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"error\":{\"code\":\"gone\",\"message\":\"left\"}}", "" },
  };
  bool all = true;
  for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) all = all && (arrive(&host, "%s", steps[i][0]), sent_frames_are("%s", steps[i][1]));
  check("the exchange in the paradigm's section \"Over HTTP\", as text on both sides, with its first, third and fourth "
        "requests resent, and a frame with no entry before the reply is acknowledged (the payload of the reply to @describe is this "
        "core's own, not the paradigm's)",
        all && events.closes == 1 && events.closed == PORTAL_GONE);

  arrive(&host, "{\"from\":\"stranger\",\"to\":\"sensor\",\"sync\":\"x\",\"queue\":[]}");
  check("a sync that cannot be read, in a frame of a connection the core does not know: gone",
        sent_frames_are("{\"from\":\"sensor\",\"to\":\"stranger\",\"error\":{\"code\":\"gone\"}}"));
  const char *broken[][2] = {
    { "a sync that cannot be read", "\"sync\":\"40962\",\"queue\":[]" },
    { "a sync above 4294967295", "\"sync\":4294967296,\"queue\":[]" },
    { "a queue that is not an array", "\"sync\":40962,\"queue\":{}" },
    { "an entry whose index cannot be read", "\"sync\":40962,\"queue\":[{\"index\":\"3\",\"call\":\"read\"}]" },
    { "an entry that is not an object", "\"sync\":40962,\"queue\":[3]" },
    { "the next entry, a call that carries an error", "\"sync\":40962,\"queue\":[{\"index\":3,\"call\":\"read\",\"error\":{\"code\":\"gone\"}}]" },
    { "the next entry, a call with an empty name", "\"sync\":40962,\"queue\":[{\"index\":3,\"call\":\"\"}]" },
  };
  for (size_t i = 0; i < sizeof broken / sizeof *broken; i++) {
    char name[160];
    bool open = open_connection("b1");
    arrive(&host, "{\"from\":\"b1\",\"to\":\"sensor\",%s}", broken[i][1]);
    snprintf(name, sizeof name, "%s ends a known connection with failed", broken[i][0]);
    check(name, open && sent_frames_are("{\"from\":\"sensor\",\"to\":\"b1\",\"error\":{\"code\":\"failed\"}}") && events.closes == 1 &&
                  events.closed == PORTAL_FAILED);
  }

  bool open = open_connection("c1");
  arrive(&host, "{\"from\":\"c1\",\"to\":\"sensor\",\"sync\":40962,\"queue\":[{\"index\":2,\"call\":\"\"},{\"index\":3,\"call\":\"read\","
                "\"trace\":true}],\"trace\":\"abc\"}");
  check("an entry that cannot be read but is a duplicate is skipped, and an unknown key is ignored: the next entry is "
        "accepted",
        open && sent_frames_are("{\"from\":\"sensor\",\"to\":\"c1\",\"sync\":3,\"queue\":[{\"index\":40963,\"reply\":3,\"payload\":{\"celsius\":21}}]}") &&
          !events.closes);
  arrive(&host, "{\"from\":\"c1\",\"to\":\"sensor\",\"error\":{\"code\":\"busy\",\"message\":\"later\"}}");
  check("an ended frame with a code the core does not know ends the connection with failed, and the core sends nothing in response",
        sent_frames_are("") && events.closes == 1 && events.closed == PORTAL_FAILED);
  open = open_connection("d1");
  arrive(&host, "{\"from\":\"d1\",\"to\":\"sensor\",\"error\":7}");
  check("an ended frame whose error cannot be read still ends the connection, with failed, and the core sends nothing in response",
        open && sent_frames_are("") && events.closes == 1 && events.closed == PORTAL_FAILED);

  visitor.api = &text_api;
  uint32_t visit = portal_open(&visitor, "sensor", 1);
  portal_flush(&visitor);
  bool entering = sent_frames_are("{\"from\":\"0000000000000000\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}");
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":1,\"queue\":[{\"index\":7,\"reply\":1}]}");
  bool in = events.opens == 1;
  uint32_t call = portal_call(&visitor, visit, "read", PORTAL_NONE);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":2,\"queue\":[{\"index\":8,\"reply\":%u,\"error\":"
                   "{\"code\":\"busy\",\"message\":\"later\"}}]}",
         (unsigned)call);
  check("a visitor core reads an unknown code in a reply as failed",
        entering && in && call == 2 && events.replies == 1 && events.replied == PORTAL_FAILED);
  portal_close(&visitor, visit);
  sent_length = 0;
  visit = portal_open(&visitor, "sensor", 1);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":1,\"queue\":[{\"index\":7,\"reply\":1,\"payload\":1,"
                   "\"error\":{\"code\":\"denied\"}}]}");
  check("a reply to @enter that cannot be read ends the visit with failed",
        visit && sent_frames_are("{\"from\":\"0000000000000000\",\"to\":\"sensor\",\"error\":{\"code\":\"failed\"}}") && events.closes == 1 &&
          events.closed == PORTAL_FAILED);
}

// Frames of another version (rule 20), with several values of the key `v`, and with the key twice.
static void other_versions(void) {
  static const char *const keys[] = { "\"v\":2", "\"v\":1", "\"v\":null", "\"v\":\"2\"", "\"v\":2,\"v\":null" };
  bool rejected = true, ended = true, visit_ended = true;
  for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) {
    arrive(&host, "{%s,\"from\":\"f1\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}", keys[i]);
    rejected = sent_frames_are("{\"from\":\"sensor\",\"to\":\"f1\",\"error\":{\"code\":\"failed\"}}") && !events.opens && !events.closes &&
               !events.calls && rejected;
    arrive(&host, "{\"from\":\"f1\",\"to\":\"sensor\",\"sync\":40961,\"queue\":[]}"); // the next frame, if a connection had begun
    rejected = sent_frames_are("{\"from\":\"sensor\",\"to\":\"f1\",\"error\":{\"code\":\"gone\"}}") && rejected;

    bool open = open_connection("f1");
    arrive(&host, "{%s,\"from\":\"f1\",\"to\":\"sensor\",\"sync\":40962,\"queue\":[]}", keys[i]);
    ended = open && sent_frames_are("{\"from\":\"sensor\",\"to\":\"f1\",\"error\":{\"code\":\"failed\"}}") && events.closes == 1 &&
            events.closed == PORTAL_FAILED && ended;

    uint32_t visit = portal_open(&visitor, "sensor", 1);
    portal_flush(&visitor);
    arrive(&visitor, "{%s,\"from\":\"sensor\",\"to\":\"0000000000000000\",\"error\":{\"code\":\"gone\"}}", keys[i]);
    visit_ended = visit && sent_frames_are("{\"from\":\"0000000000000000\",\"to\":\"sensor\",\"error\":{\"code\":\"failed\"}}") && events.closes == 1 &&
                  events.closed == PORTAL_FAILED && visit_ended;
    portal_close(&visitor, visit); // does nothing if the visit has ended
  }
  check("a host gets a frame with the key `v` from a visitor that it does not know, whatever the key's value: failed, and no connection begins", rejected);
  check("a host gets such a frame in an open connection: the connection ends with failed", ended);
  check("a visitor that is entering gets such a frame from the host: the visit ends with failed", visit_ended);
  arrive(&host, "{\"v\":2,\"from\":\"f1\",\"to\":\"elsewhere\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}");
  bool silent = sent_frames_are("");
  arrive(&host, "{\"v\":2,\"from\":\"\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}");
  check("a frame with the key `v` for a name that is not exposed, and one whose `from` is not an id, get no response", sent_frames_are("") && silent);
}

// Three actions: `levels` returns how many arrays its payload has, one inside the other, `read` does not read its payload,
// and `echo` returns it.
static portal_code count_levels(const portal_event *call, portal_writer *answer, const void *context) {
  portal_reader r = portal_reader_of(call->body);
  uint32_t levels = 1;
  (void)context;
  while (portal_read(&r, PORTAL_LIST)) levels++;
  if (!r.at) return PORTAL_FAILED;
  portal_write(answer, PORTAL_UINT, levels);
  return PORTAL_OK;
}
static portal_code echo(const portal_event *call, portal_writer *answer, const void *context) {
  (void)context;
  portal_write_packed(answer, call->body);
  return PORTAL_OK;
}
static const portal_action reader_actions[] = { { "levels", count_levels }, { "read", read_celsius }, { "echo", echo } };

// Payloads that cannot be converted: only the call with such a payload fails.
static void payloads(void) {
  char deep[2 * 65 + 1], fits[2 * 64 + 1];
  memset(deep, '[', 65), memset(deep + 65, ']', 65), deep[130] = 0;
  memset(fits, '[', 64), memset(fits + 64, ']', 64), fits[128] = 0;
  char deeper[2 * 300 + 1]; // from a side with a higher limit: more than twice the levels that this side converts
  memset(deeper, '[', 300), memset(deeper + 300, ']', 300), deeper[600] = 0;
  const struct {
    const char *action, *payload, *reply, *name;
  } calls[] = {
    { "levels", fits, "\"payload\":64", "a call with a payload nested 64 deep: the action reads it" },
    { "levels", deep, "\"error\":{\"code\":\"failed\"}",
      "a call with a payload nested 65 deep: the action that reads it replies with failed, and the connection stays open" },
    { "levels", "1e400", "\"error\":{\"code\":\"failed\"}",
      "a call with a number too large for a 64-bit float: the action that reads it replies with failed, and the connection stays open" },
    { "read", deep, "\"payload\":{\"celsius\":21}", "a call with a payload nested 65 deep: an action that does not read it runs" },
    { "echo", deep, "\"error\":{\"code\":\"failed\",\"message\":\"the value has no JSON form\"}",
      "a call with a payload nested 65 deep: the reply of an action that returns it is failed, because it has no JSON form" },
    { "write", deep, "\"error\":{\"code\":\"unknown\"}", "a call with a payload nested 65 deep, to an action that does not exist: unknown" },
    { "levels", deeper, "\"error\":{\"code\":\"failed\"}",
      "a call with a payload nested 300 deep: the action that reads it replies with failed, and the connection stays open" },
    { "levels", "[]", "\"payload\":1", "after all of these calls, the next one on the same connection runs" },
  };
  portal_expose(&host, "reader", "reads payloads", PORTAL_ACTIONS(reader_actions), NULL);
  arrive(&host, "{\"from\":\"e1\",\"to\":\"reader\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\",\"payload\":%s}]}", deep);
  bool open = sent_frames_are("{\"from\":\"reader\",\"to\":\"e1\",\"sync\":1,\"queue\":[{\"index\":40961,\"reply\":1}]}");
  for (int i = 0; i < (int)(sizeof calls / sizeof *calls); i++) {
    arrive(&host, "{\"from\":\"e1\",\"to\":\"reader\",\"sync\":%d,\"queue\":[{\"index\":%d,\"call\":\"%s\",\"payload\":%s}]}", 40961 + i, 2 + i,
           calls[i].action, calls[i].payload);
    check(calls[i].name, open && !events.closes &&
                           sent_frames_are("{\"from\":\"reader\",\"to\":\"e1\",\"sync\":%d,\"queue\":[{\"index\":%d,\"reply\":%d,%s}]}", 2 + i, 40962 + i,
                                           2 + i, calls[i].reply));
  }

  uint32_t visit = portal_open(&visitor, "sensor", 1);
  portal_flush(&visitor);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":1,\"queue\":[{\"index\":7,\"reply\":1,\"payload\":%s}]}", deep);
  check("the reply to @enter with a payload nested 65 deep: its payload is not read, and the visit opens", events.opens == 1 && !events.closes);
  portal_call(&visitor, visit, "read", PORTAL_NONE);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":2,\"queue\":[{\"index\":8,\"reply\":2,\"payload\":%s}]}", deep);
  check("a reply with a payload nested 65 deep: the application gets a value that every reader fails on, and the visit stays open",
        events.replies == 1 && events.replied == PORTAL_OK && events.unreadable && !events.closes &&
          sent_frames_are("{\"from\":\"0000000000000000\",\"to\":\"sensor\",\"sync\":8,\"queue\":[]}"));
  portal_call(&visitor, visit, "read", PORTAL_NONE);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":3,\"queue\":[{\"index\":9,\"reply\":3,\"payload\":{\"celsius\":21}}]}");
  check("after that reply, the next call of the same visit gets its reply",
        events.replies == 1 && events.replied == PORTAL_OK && !events.unreadable && !events.closes);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":3,\"queue\":[{\"index\":10,\"call\":\"changed\",\"payload\":%s}]}", deep);
  check("a call of the host with a payload nested 65 deep: the application gets it with a value that every reader fails on, and only that call fails",
        events.calls == 1 && events.unreadable && !events.closes &&
          sent_frames_are("{\"from\":\"0000000000000000\",\"to\":\"sensor\",\"sync\":10,\"queue\":[{\"index\":4,\"reply\":10,\"error\":{\"code\":\"failed\"}}]}"));
  portal_call(&visitor, visit, "read", PORTAL_NONE);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":5,\"queue\":[{\"index\":11,\"reply\":5,\"payload\":%s}]}", deeper);
  check("a reply with a payload nested 300 deep: the application gets a value that every reader fails on, and the visit stays open",
        events.replies == 1 && events.replied == PORTAL_OK && events.unreadable && !events.closes &&
          sent_frames_are("{\"from\":\"0000000000000000\",\"to\":\"sensor\",\"sync\":11,\"queue\":[]}"));
  portal_call(&visitor, visit, "read", PORTAL_NONE);
  arrive(&visitor, "{\"from\":\"sensor\",\"to\":\"0000000000000000\",\"sync\":6,\"queue\":[{\"index\":12,\"reply\":6,\"payload\":{\"celsius\":21}}]}");
  check("after that reply too, the next call of the same visit gets its reply",
        events.replies == 1 && events.replied == PORTAL_OK && !events.unreadable && !events.closes);
  portal_close(&visitor, visit);
}

// ── part 5: the size bounds ──────────────────────────────────────────────────

static void bounds(void) {
  static uint8_t frame[2048];
  portal_writer w = PORTAL_WRITER(frame);
  portal_write(&w, PORTAL_LIST, 5); // [0, "a", "b", 0, [<[23, 23, 0, <>]>, ...]]: 255 replies whose payload is empty
  portal_write(&w, PORTAL_UINT, 0);
  portal_write_text(&w, "a");
  portal_write_text(&w, "b");
  portal_write(&w, PORTAL_UINT, 0);
  portal_write(&w, PORTAL_LIST, 255);
  for (size_t i = 0; i < 255; i++) portal_write_packed(&w, (portal_bytes){ (const uint8_t[]){ 0x45, 0x84, 23, 23, 0, 0x40 }, 6 });
  portal_bytes bytes = portal_written(&w), text = convert_checked(portal_frame_to_json, bytes, result, sizeof result);
  check("the text of an n-byte frame is at most 15 * n bytes, and a frame of 6-byte entries, each a reply whose "
        "payload has no JSON form, comes close to that bound",
        bytes.at && text.at && text.length <= PORTAL_JSON_TEXT_SIZE(bytes.length) && text.length > 14 * bytes.length);
  portal_bytes number = convert_text(portal_json_to_value, "1.5");
  portal_bytes floats = convert_text(portal_json_to_frame, QUEUE("{\"index\":2,\"call\":\"a\",\"payload\":[1.5,1.5,1.5,1.5,1.5,1.5]}"));
  check("the bytes converted from n bytes of text are at most 3 * n, which 1.5 reaches, and a frame stays below it",
        number.length == PORTAL_JSON_FRAME_SIZE(3) && floats.at &&
          floats.length < PORTAL_JSON_FRAME_SIZE(strlen(QUEUE("{\"index\":2,\"call\":\"a\",\"payload\":[1.5,1.5,1.5,1.5,1.5,1.5]}"))));
}

// ── part 6: the fuzz test ────────────────────────────────────────────────────

enum { MUTATIONS = 200000 };
static portals_core fuzz_core;
static int frames_without_text; // frames the fuzzed core sent that have no text

static void fuzz_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  (void)link, (void)core;
  frames_without_text += !convert_checked(portal_frame_to_json, (portal_bytes){ frame, length }, text_buffer, sizeof text_buffer).at;
}

// The host counts from 40961, like the host of the paradigm's frames, so the syncs in those frames can acknowledge its
// entries.
static const portal_api fuzz_api = { .etherSend = fuzz_send, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                     .allow = portal_anyone, .random = random_40960, PORTAL_CBOR, PORTAL_OPERATIONS };

// Passes a frame to the fuzzed core. Returns the number of visitors that entered.
static size_t fuzz_arrive(portal_bytes frame, uint32_t link) {
  size_t entered = 0;
  portal_arrival arrival = portal_arrive(link, 0, frame.at, frame.length);
  portal_event event;
  while (portal_next(&fuzz_core, &arrival, &event)) entered += event.type == PORTAL_OPEN;
  portal_flush(&fuzz_core);
  return entered;
}

// Writes a mutated copy of a seed into `into`. One or two mutations are applied: a bit is flipped, a byte is removed,
// inserted or replaced, the input is truncated, or two seeds are spliced. Half of the inserted and replacement bytes
// are JSON syntax characters for text, and CBOR heads for bytes.
static size_t mutate(uint8_t *into, size_t size, const portal_bytes *seeds, size_t count, bool text) {
  static const char tokens[] = "{}[]\",:\\0123456789-+.eEutrfalsn \t";
  static const uint8_t heads[] = { 0x00, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x20, 0x3b, 0x40, 0x41, 0x58, 0x5f, 0x60, 0x61, 0x7f,
                                   0x80, 0x81, 0x9f, 0xa0, 0xa1, 0xc0, 0xf4, 0xf6, 0xf7, 0xf9, 0xfa, 0xfb, 0xff };
  portal_bytes seed = seeds[random64() % count];
  size_t length = seed.length < size ? seed.length : size;
  memcpy(into, seed.at, length);
  for (uint64_t n = 1 + random64() % 2; n > 0; n--) {
    size_t at = length ? (size_t)(random64() % length) : 0;
    uint64_t kind = random64() % 7; // 0 a bit flipped, 1 a byte removed, 2 a byte inserted, 3 truncated, 4 spliced, 5 and 6 a byte replaced
    if (kind >= 5 && length) into[at] = random64() % 2 ? (uint8_t)random64() : text ? (uint8_t)tokens[random64() % (sizeof tokens - 1)] : heads[random64() % sizeof heads];
    if (kind == 0 && length) into[at] = (uint8_t)(into[at] ^ 1u << random64() % 8);
    if (kind == 1 && length) memmove(into + at, into + at + 1, length - at - 1), length--;
    if (kind == 2 && length < size) {
      memmove(into + at + 1, into + at, length - at), length++;
      into[at] = random64() % 2 ? (uint8_t)random64() : text ? (uint8_t)tokens[random64() % (sizeof tokens - 1)] : heads[random64() % sizeof heads];
    }
    if (kind == 3) length = at;
    if (kind == 4) {
      portal_bytes other = seeds[random64() % count];
      size_t from = other.length ? (size_t)(random64() % other.length) : 0, more = other.length - from;
      if (more > size - at) more = size - at;
      memcpy(into + at, other.at + from, more), length = at + more;
    }
  }
  return length;
}

static void fuzz(void) {
  static portal_bytes texts[256], frames[256];
  static uint8_t frame_buffers[256][512];
  static uint8_t input[4096];
  size_t text_count = 0, frame_count = 0, entered = 0, frames_read = 0, frames_with_text = 0, round_trip_failures = 0;
  static const char *const extra[] = {
    QUEUE("{\"index\":2,\"call\":\"a\",\"payload\":{\"k\":[1.5,-2,\"\\u00e9\\ud83d\\ude00\\n\",true,null,1e300,{\"z\":[]}]}}"),
    QUEUE("{\"index\":2,\"reply\":1,\"payload\":[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]}"),
    QUEUE("{\"index\":2,\"reply\":1,\"error\":{\"code\":\"timeout\",\"message\":\"\\\"\\\\\\/\\b\\f\\n\\r\\t\\u0001\"}}"),
    "{\"from\":\"sensor\",\"to\":\"3a1aa6e23fe54021\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}",
    "{\"from\":\"3a1aa6e23fe54021\",\"to\":\"sensor\",\"sync\":0,\"queue\":[{\"index\":1,\"call\":\"@enter\"}]}",
  };
  for (size_t i = 0; i < sizeof paradigm_texts / sizeof *paradigm_texts; i++) texts[text_count++] = portal_bytes_of(paradigm_texts[i].text);
  for (size_t i = 0; i < sizeof frame_text_cases / sizeof *frame_text_cases; i++) texts[text_count++] = portal_bytes_of(frame_text_cases[i].text);
  for (size_t i = 0; i < sizeof extra / sizeof *extra; i++) texts[text_count++] = portal_bytes_of(extra[i]);
  for (size_t i = 0; i < text_count && frame_count < 256; i++) { // the frames of the texts, and the frames of the cases above
    portal_writer w = PORTAL_WRITER(frame_buffers[frame_count]);
    if (portal_json_to_frame(texts[i], &w) && w.length <= w.capacity) frames[frame_count++] = portal_written(&w);
  }
  for (size_t i = 0; i < sizeof frame_byte_cases / sizeof *frame_byte_cases && frame_count < 256; i++)
    if ((frames[frame_count] = unhex(frame_byte_cases[i].hex, frame_buffers[frame_count], sizeof frame_buffers[frame_count])).length) frame_count++;
  // The frames of these texts are not in `frames`, because they do not convert to text.
  for (size_t i = 0; i < sizeof other_version_texts / sizeof *other_version_texts; i++) texts[text_count++] = portal_bytes_of(other_version_texts[i]);
  fuzz_core.api = &fuzz_api;
  portal_expose(&fuzz_core, "sensor", "A temperature sensor", PORTAL_ACTIONS(sensor_actions), NULL);
  for (int i = 0; i < MUTATIONS; i++) { // text, as it arrives
    // The paradigm's visitor enters again, so that frames of its connection reach a connection that the core knows.
    if (i % 8 == 0) {
      uint8_t enter[128];
      portal_writer w = PORTAL_WRITER(enter);
      portal_json_to_frame(texts[0], &w);
      fuzz_arrive(portal_written(&w), 1);
    }
    portal_bytes text = { input, mutate(input, sizeof input, texts, text_count, true) };
    portal_bytes frame = convert_checked(portal_json_to_frame, text, frame_buffer, sizeof frame_buffer);
    convert_checked(portal_json_to_value, text, result, sizeof result);
    if (!frame.at) continue;
    frames_read++;
    convert_checked(portal_frame_to_json, frame, text_buffer, sizeof text_buffer);
    entered += fuzz_arrive(frame, 1 + (uint32_t)i % 3);
    if (i % 64 == 0) portal_tick(&fuzz_core);
  }
  for (int i = 0; i < MUTATIONS; i++) { // frames, as a core sends them, and values
    portal_bytes bytes = { input, mutate(input, sizeof input, frames, frame_count, false) };
    for (int value = 0; value < 2; value++) {
      static uint8_t first_text[1 << 16];
      conversion out = value ? portal_value_to_json : portal_frame_to_json, in = value ? portal_json_to_value : portal_json_to_frame;
      portal_bytes text = convert_checked(out, bytes, first_text, sizeof first_text);
      if (!text.at) continue;
      frames_with_text += !value;
      // The text, converted to bytes and back, must be the same text.
      portal_bytes bytes_again = convert_checked(in, text, frame_buffer, sizeof frame_buffer);
      portal_bytes text_again = bytes_again.at ? convert_checked(out, bytes_again, text_buffer, sizeof text_buffer) : PORTAL_NONE;
      first_text[text.length < sizeof first_text ? text.length : sizeof first_text - 1] = 0;
      if (same_bytes(text_again, text)) continue;
      // An empty name cannot be read as text: the entry ends its connection either way.
      if (!text_again.at && strstr((const char *)first_text, "\"call\":\"\"")) continue;
      if (!round_trip_failures++) show("bytes", bytes, true), show("text", text, false), show("bytes again", bytes_again, true), show("text again", text_again, false);
    }
  }
  printf("    %d mutated text inputs, of which %zu were frames, and %zu visitors entered; %d mutated frames, of which %zu converted to text\n",
         MUTATIONS, frames_read, entered, MUTATIONS, frames_with_text);
  check("200,000 mutated text inputs: each converted with no sanitizer report, and each resulting frame converted back and passed to a core",
        frames_read > MUTATIONS / 10 && entered > 0);
  check("every frame the core sent during the fuzz test converts to text", !frames_without_text);
  check("200,000 mutated frames and values: each converted with no sanitizer report, and each text, converted to "
        "bytes and back, is the same text",
        frames_with_text > MUTATIONS / 10 && !round_trip_failures);
}

int main(int argc, char **argv) {
  if (argc != 2) {
    printf("usage: json <the paradigm's examples.txt>\n");
    return 2;
  }
  printf("1. values\n");
  values();
  printf("2. frames\n");
  frames();
  printf("3. the paradigm's test cases\n");
  if (!paradigm(argv[1])) return 1;
  printf("4. the rules through a core\n");
  rules();
  other_versions();
  payloads();
  printf("5. the size bounds\n");
  bounds();
  printf("6. the fuzz test\n");
  fuzz();
  check("every conversion counts the same length at every capacity, and stays within the bound", !mismatches);
  printf("---\n%s, %d checks\n", failed ? "FAIL" : "PASS", checks);
  return failed ? 1 : 0;
}
