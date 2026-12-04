// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// An ether over a stream of bytes that carries frames for this end alone, such as a pipe or a serial port. A
// frame travels behind its length in two bytes, high byte first. The stream is one link, ETHER_STREAM_LINK.
//
// It has no `listen` and no `unlisten`: every frame that arrives goes to the core. A poll asks `get` for the bytes
// the arriving frame still needs, never for more, waiting only the first time, and hands on at most one frame.
// What was read stays for the next poll. A frame longer than the buffer, or of no bytes, is read and passed over.
// When the stream closes, what was half read is dropped and the link ends, with "the stream closed". A frame of
// more than 65,535 bytes is not sent. The waiting is in the program's `get`: nothing here reads a clock.
#ifndef ETHER_STREAM_H
#define ETHER_STREAM_H

#include "ether.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ETHER_STREAM_LINK 1

typedef struct ether_stream ether_stream;

struct ether_stream {
  ether base; // first: a stream ether is an ether

  // The program's two functions over its stream.
  // Reads bytes that arrived: at most `size` of them, waiting at most `wait_ms` for the first. Returns how many
  // it read. 0: none came in that time. Below 0: the stream closed.
  int (*get)(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms);
  // Writes `length` bytes, all of them. A stream that is closed takes none.
  void (*put)(ether_stream *stream, const uint8_t *bytes, size_t length);

  uint8_t *frame;  // where a frame that arrives is read: the program's buffer
  size_t capacity; // its size, the largest frame taken
  uint32_t who;    // who the stream vouches for, or 0
  void *context;   // the program's own

  // The ether's own, all zero to start with.
  size_t have;     // the bytes read of the frame that is arriving, its head included
  uint8_t head[2]; // that frame's length
};

// Makes a stream ether of one that is all zero: its two functions and the buffer for a frame that arrives.
// Returns it as an ether, to plug into a core.
ether *ether_stream_init(ether_stream *stream, int (*get)(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms),
                         void (*put)(ether_stream *stream, const uint8_t *bytes, size_t length), uint8_t *frame, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
