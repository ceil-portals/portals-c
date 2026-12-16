// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A command-line tool for testing the JSON packager from other programs. It converts each line of its standard input
// with the packager, and prints one line for each.
//
//   convert to-frame         reads a line of JSON text, and prints the frame as lower-case hex
//   convert to-json          reads a line of hex, and prints the frame as JSON text
//   convert value-to-bytes   reads a line of JSON text, and prints the value as lower-case hex
//   convert value-to-json    reads a line of hex, and prints the value as JSON text
//
// It prints - when the function returns false. A line ends with a line feed, or with the end of the input. A line of
// hex that holds anything other than pairs of hex digits makes the tool exit with status 2.
#include "portals_json.h"
#include <stdio.h>
#include <stdlib.h>

static int nibble(uint8_t c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int main(int argc, char **argv) {
  static const struct {
    const char *name;
    bool (*convert)(portal_bytes from, portal_writer *into);
    bool text; // the input lines are text, and the output is hex
  } modes[] = { { "to-frame", portal_json_to_frame, true },
                { "to-json", portal_frame_to_json, false },
                { "value-to-bytes", portal_json_to_value, true },
                { "value-to-json", portal_value_to_json, false } };
  size_t mode = 0, length = 0, capacity = 1 << 16;
  while (argc == 2 && mode < 4 && strcmp(argv[1], modes[mode].name)) mode++;
  if (argc != 2 || mode == 4) {
    fprintf(stderr, "usage: convert to-frame | to-json | value-to-bytes | value-to-json\n");
    return 2;
  }
  uint8_t *input = malloc(capacity);
  for (size_t count; input && (count = fread(input + length, 1, capacity - length, stdin)) > 0;) {
    length += count;
    uint8_t *more = length < capacity ? input : realloc(input, capacity *= 2);
    if (!more) free(input);
    input = more;
  }
  if (!input) return 3;
  for (size_t at = 0, end, line_number = 1; at < length; at = end + 1, line_number++) {
    for (end = at; end < length && input[end] != '\n';) end++;
    portal_bytes line = { input + at, end - at };
    // The hex is decoded in place: each byte is written at or before the digits it is read from.
    if (!modes[mode].text) {
      bool hex = line.length % 2 == 0;
      for (size_t i = 0; hex && i < line.length / 2; i++) {
        int high = nibble(input[at + 2 * i]), low = nibble(input[at + 2 * i + 1]);
        hex = high >= 0 && low >= 0;
        if (hex) input[at + i] = (uint8_t)(high << 4 | low);
      }
      if (!hex) {
        fflush(stdout);
        fprintf(stderr, "convert: line %zu is not hex\n", line_number);
        return 2;
      }
      line.length /= 2;
    }
    size_t size = modes[mode].text ? PORTAL_JSON_FRAME_SIZE(line.length) : PORTAL_JSON_TEXT_SIZE(line.length);
    uint8_t *out = malloc(size + 1);
    portal_writer w = { out, size, 0 };
    if (!out) return 3;
    bool converted = modes[mode].convert(line, &w);
    if (converted && w.length > size) {
      fprintf(stderr, "convert: a result of %zu bytes exceeds the bound of %zu\n", w.length, size);
      return 1;
    }
    for (size_t i = 0; converted && modes[mode].text && i < w.length; i++) printf("%02x", out[i]);
    if (converted && !modes[mode].text) fwrite(out, 1, w.length, stdout);
    printf(converted ? "\n" : "-\n");
    free(out);
  }
  free(input);
  return 0;
}
