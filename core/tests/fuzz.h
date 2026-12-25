// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// What the fuzz tests of the frame readers share: the inputs, and the loop that passes them to a reader. The fuzz test
// of a library is one file, its tests/fuzz.c. It includes this once and defines `readers`, the table of what it tests.
// fuzz.mk builds it in two ways.
//
// As a program with a `main`, for `make test`:
//   fuzz CASES COUNT       passes the test cases to each reader, then COUNT mutated ones, and prints one line for each
//                          reader
//   fuzz CASES seeds DIR   writes the test cases, in the form that each reader reads, to files in DIR/<reader>
// CASES is the paradigm's examples.txt. A mutated input is a test case after one to three changes: a bit is flipped, a
// part is cut out, a length is changed, bytes are inserted, or another test case is joined to it. The generator has a
// fixed seed, so two runs with the same COUNT use the same inputs. When a check fails or a sanitizer stops the program,
// the input is printed in hex.
//
// With -DREADER=<reader> and -fsanitize=fuzzer, for `make fuzz`: a libFuzzer program that tests this one reader.
#include "portals.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct {
  const char *name;
  // Passes one input to the code under test, and checks the result. Returns whether the input was accepted.
  bool (*read)(portal_bytes input, const void *context);
  const void *context;
  // Writes the frame of a test case in the form that this reader reads. Returns false if it has none. NULL: the frame itself.
  bool (*start)(portal_bytes frame, portal_writer *input);
  // Writes the next input, and returns its length. NULL: a mutated test case.
  size_t (*make)(uint8_t *into, size_t size);
} reader;

extern const reader readers[]; // the last one has no name

static void (*on_failure)(void); // prints the input that is being read. NULL in a libFuzzer program, which does that itself

// Stops the program if a check fails. `rule` is what must be true.
static inline void must(bool ok, const char *rule) {
  if (ok) return;
  fprintf(stderr, "FAIL  %s\n", rule);
  if (on_failure) on_failure();
  abort();
}

// Returns a copy of some bytes at the end of a buffer that is one byte longer, so that a sanitizer reports a read or a
// write after them, even if there are none. The caller frees the buffer: free(copy - 1).
static inline uint8_t *copy_of(portal_bytes bytes) {
  uint8_t *buffer = malloc(1 + bytes.length);
  must(buffer, "the test gets the memory it needs");
  if (bytes.length) memcpy(buffer + 1, bytes.at, bytes.length);
  return buffer + 1;
}

// ── the generator ────────────────────────────────────────────────────────────

enum { MAX_CASES = 64, INPUT_SIZE = 4096 };
static portal_bytes frames[MAX_CASES], cases[MAX_CASES]; // the test cases: their frames, and the form that the current reader reads
static size_t frame_count, case_count;
static uint64_t seed;

// Returns the next number of a fixed sequence (splitmix64).
static inline uint64_t random64(void) {
  uint64_t z = (seed += 0x9e3779b97f4a7c15);
  z = (z ^ z >> 30) * 0xbf58476d1ce4e5b9;
  z = (z ^ z >> 27) * 0x94d049bb133111eb;
  return z ^ z >> 31;
}

// Writes a mutated copy of a test case into `into`, which holds `size` bytes, and returns its length.
static inline size_t mutated(uint8_t *into, size_t size) {
  portal_bytes from = cases[random64() % case_count];
  size_t length = from.length < size ? from.length : size;
  memcpy(into, from.at, length);
  for (uint64_t changes = 1 + random64() % 3; changes; changes--) {
    portal_bytes other = cases[random64() % case_count];
    uint64_t dice = random64();
    bool even = dice % 2 == 0;
    size_t at = (size_t)(random64() % (length + 1)), rest = length - at, part = (size_t)(1 + (dice >> 8) % 8),
           in_other = (size_t)((dice >> 16) % other.length);
    uint8_t here = rest ? into[at] : 0;
    switch (random64() % 5) {
    case 0: // a bit is flipped
      if (rest) into[at] = (uint8_t)(here ^ 1u << part % 8);
      break;
    case 1: // a part is cut out, or everything after a place
      if (even || part > rest) part = rest;
      memmove(into + at, into + at + part, rest - part);
      length -= part;
      break;
    case 2: // a length is changed: by one, or as the head of a CBOR item holds it, in the low five bits
      if (rest) into[at] = (uint8_t)(even ? (here & 0xE0) | (dice >> 8 & 31) : here + (part % 2 ? 1u : 255u));
      break;
    case 3: // bytes are inserted: random ones, a part of another test case, or the byte at that place up to 1,024 times
      if (dice % 3 == 0) part = (size_t)(1 + (dice >> 8) % 1024);
      if (part > size - length) part = size - length;
      memmove(into + at + part, into + at, rest);
      for (size_t i = 0; i < part; i++) into[at + i] = dice % 3 == 0 ? here : dice % 3 == 1 ? (uint8_t)random64() : other.at[(in_other + i) % other.length];
      length += part;
      break;
    default: // another test case is joined to it: whole after the whole input, or from a place in one to a place in the other
      if (even) at = length, in_other = 0;
      part = other.length - in_other < size - at ? other.length - in_other : size - at;
      memcpy(into + at, other.at + in_other, part);
      length = at + part;
    }
  }
  return length;
}

#ifdef READER
// ── the libFuzzer program ────────────────────────────────────────────────────

#define TEXT_OF(name) #name
#define NAME_OF(reader) TEXT_OF(reader)

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  const reader *one = readers;
  while (strcmp(one->name, NAME_OF(READER))) one++;
  one->read((portal_bytes){ data, size }, one->context);
  return 0;
}

#else
// ── the program for `make test` ──────────────────────────────────────────────

#include <sanitizer/common_interface_defs.h>

static const reader *current; // the reader that is being tested, its input, and that input's number
static portal_bytes input;
static size_t number;

static void print_input(void) {
  fprintf(stderr, "%s, input %zu: ", current->name, number);
  for (size_t i = 0; i < input.length; i++) fprintf(stderr, "%02x", input.at[i]);
  fprintf(stderr, "\n");
}

// Adds the frame of a test case, from its hex.
static void add_frame(const char *hex, size_t digits) {
  static uint8_t bytes[1 << 14];
  static size_t used;
  must(frame_count < MAX_CASES && used + digits / 2 <= sizeof bytes, "the test cases fit in the test's memory");
  frames[frame_count++] = (portal_bytes){ bytes + used, digits / 2 };
  for (unsigned byte; digits > 1 && sscanf(hex, "%2x", &byte) == 1; hex += 2, digits -= 2) bytes[used++] = (uint8_t)byte;
}

// Reads the frames of the paradigm's test cases: the valid ones, those of another version, and those that must be dropped.
// Every other line is skipped: core/tests/paradigm.c tests the format of the file.
static void read_frames(const char *path) {
  static char line[1 << 14];
  FILE *file = fopen(path, "rb");
  while (file && fgets(line, sizeof line, file)) {
    char kind[8];
    int from = 0, to = 0; // the hex
    if (sscanf(line, "%7s %n%*[0-9a-f]%n", kind, &from, &to) != 1) continue;
    if (strcmp(kind, "valid") && strcmp(kind, "other") && strcmp(kind, "drop")) continue;
    if (to > from) add_frame(line + from, (size_t)(to - from));
  }
  if (file) fclose(file);
}

// Test cases that the paradigm's file does not contain:
//   - two frames whose queue states one entry and contains none, before a connection has begun and in an open one;
//   - a first frame and a later one whose entries have fewer items in their list than a call or a reply needs, and the
//     missing ones behind the list: <[1], "@enter">, and <[3], "read">, <[3, 1], 0>, <[], 3, "read">;
//   - a first frame whose payload has every kind of JSON value;
//   - a value of 64 nested lists around a byte string, which would be an array on level 65 of a JSON text;
//   - two frames of another version, from the visitor of the test cases and from its host.
static const char *const more_cases[] = {
  "8500782433613161613665322d336665352d343032312d393532612d3938643831326638633333386673656e736f720081",
  "8500782433613161613665322d336665352d343032312d393532612d3938643831326638633333386673656e736f7219a00281",
  "8500782433613161613665322d336665352d343032312d393532612d3938643831326638633333386673656e736f7200814981016640656e746572",
  "8500782433613161613665322d336665352d343032312d393532612d3938643831326638633333386673656e736f7219a00283478103647265616444820301004780036472656164",
  "85006261316673656e736f720081583183016640656e746572582688fb3ff8000000000000216ac3a9f09f9880225c0a01f5f4f6fb7e37e43c8800759ca1616b80",
  "818181818181818181818181818181818181818181818181818181818181818181818181818181818181818181818181818181818181818181818181818181814100",
  "8304782433613161613665322d336665352d343032312d393532612d3938643831326638633333386673656e736f72",
  "83046673656e736f72782433613161613665322d336665352d343032312d393532612d393864383132663863333338",
};

int main(int argc, char **argv) {
  static uint8_t room[MAX_CASES][INPUT_SIZE], next[INPUT_SIZE];
  bool seeds = argc == 4 && !strcmp(argv[2], "seeds");
  if (argc != 3 && !seeds) {
    printf("usage: fuzz <the paradigm's examples.txt> <count>, or fuzz <the paradigm's examples.txt> seeds <folder>\n");
    return 2;
  }
  read_frames(argv[1]);
  if (!frame_count) {
    printf("there is no test case in %s (make takes its folder from PARADIGM)\n", argv[1]);
    return 1;
  }
  for (size_t i = 0; i < sizeof more_cases / sizeof *more_cases; i++) add_frame(more_cases[i], strlen(more_cases[i]));
  size_t count = seeds ? 0 : strtoul(argv[2], NULL, 10);
  on_failure = print_input;
  __sanitizer_set_death_callback(print_input);
  for (current = readers; current->name; current++) {
    seed = 0x5eed, case_count = 0;
    for (size_t i = 0; i < frame_count; i++) {
      portal_writer w = PORTAL_WRITER(room[case_count]);
      if (!current->start) cases[case_count++] = frames[i];
      else if (current->start(frames[i], &w)) cases[case_count++] = portal_written(&w);
    }
    size_t accepted = 0;
    for (number = 0; number < case_count + count; number++) {
      input = !current->make && number < case_count ? cases[number]
                                                    : (portal_bytes){ next, (current->make ? current->make : mutated)(next, sizeof next) };
      if (seeds) {
        char path[4096];
        snprintf(path, sizeof path, "%s/%s/%zu", argv[3], current->name, number);
        FILE *file = fopen(path, "wb");
        must(file && fwrite(input.at, 1, input.length, file) == input.length && !fclose(file), "the file can be written");
        continue;
      }
      uint8_t *copy = copy_of(input);
      input.at = copy;
      accepted += current->read(input, current->context);
      free(copy - 1);
    }
    if (seeds) continue;
    bool enough = accepted > number / 20; // otherwise the inputs test little more than the first check of the reader
    printf("c, %s: %s, %zu inputs, %zu of them accepted\n", current->name, enough ? "PASS" : "FAIL", number, accepted);
    if (!enough) return 1;
  }
  return 0;
}
#endif
