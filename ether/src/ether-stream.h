// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// An ether over a byte stream that carries frames only for this end, such as a pipe or a serial port. Each
// frame is prefixed with its length as a 2-byte big-endian integer. The stream is one link, ETHER_STREAM_LINK.
//
// It has no `listen` and no `unlisten`: every frame that arrives goes to the core. A poll asks `get` for the bytes
// the incoming frame still needs, never for more, waiting only on the first call, and passes on at most one frame.
// What was read is kept for the next poll. A frame longer than the buffer, or an empty frame, is read and skipped.
// When the stream closes, a partly read frame is dropped and the link ends, with "the stream closed". A frame of
// more than 65,535 bytes is not sent. The waiting happens in the application's `get`: nothing here reads a clock.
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

  // The application's two functions over its stream.
  // Reads bytes that arrived: at most `size` of them, waiting at most `wait_ms` for the first. Returns how many
  // it read, 0 if none arrived in that time, or a negative value if the stream closed.
  int (*get)(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms);
  // Writes all `length` bytes. A closed stream accepts none.
  void (*put)(ether_stream *stream, const uint8_t *bytes, size_t length);

  uint8_t *frame;  // where an incoming frame is read: the application's buffer
  size_t capacity; // its size, the largest frame accepted
  uint32_t who;    // the sender's identity, as reported by the ether, or 0 if it identifies nobody
  void *context;   // the application's own

  // The ether's own state, all zero at the start.
  size_t have;     // the bytes read so far of the incoming frame, its head included
  uint8_t head[2]; // that frame's length
};

// Sets up a stream ether that is all zero, with its two functions and the buffer for incoming frames.
// Returns it as an ether, to plug into a core.
ether *ether_stream_init(ether_stream *stream, int (*get)(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms),
                         void (*put)(ether_stream *stream, const uint8_t *bytes, size_t length), uint8_t *frame, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif
