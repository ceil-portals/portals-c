// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The stream ether: frames prefixed with a 2-byte length, over the application's `get` and `put`. ether-stream.h
// describes how it behaves.
#include "ether-stream.h"

static void stream_send(ether *e, uint32_t link, const uint8_t *frame, size_t length) {
  ether_stream *stream = (ether_stream *)e;
  uint8_t head[2] = { (uint8_t)(length >> 8), (uint8_t)length };
  (void)link;
  if (length > 0xFFFF) return;
  stream->put(stream, head, 2);
  stream->put(stream, frame, length);
}

// The head is read into `head`, and the frame into `frame`. A frame longer than `frame` is read over the start
// of the buffer, a buffer at a time, and skipped.
static bool stream_poll(ether *e, int32_t wait_ms) {
  ether_stream *stream = (ether_stream *)e;
  for (bool arrived = false;; arrived = true) {
    uint8_t *into;
    size_t want;
    if (stream->have < 2) {
      into = stream->head + stream->have;
      want = 2 - stream->have;
    } else {
      size_t length = (size_t)stream->head[0] << 8 | stream->head[1], at = stream->have - 2;
      if (at == length) {
        stream->have = 0;
        if (length && length <= stream->capacity) ether_receive(e, ETHER_STREAM_LINK, stream->who, stream->frame, length);
        return true;
      }
      into = length <= stream->capacity ? stream->frame + at : stream->frame;
      want = length - at;
      if (length > stream->capacity && want > stream->capacity) want = stream->capacity;
    }
    int got = stream->get(stream, into, want, arrived ? 0 : wait_ms);
    if (got < 0) {
      stream->have = 0;
      ether_ended(e, ETHER_STREAM_LINK, "the stream closed");
      return true;
    }
    if (!got) return arrived;
    stream->have += (size_t)got;
  }
}

ether *ether_stream_init(ether_stream *stream, int (*get)(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms),
                         void (*put)(ether_stream *stream, const uint8_t *bytes, size_t length), uint8_t *frame, size_t capacity) {
  stream->base.send = stream_send;
  stream->base.poll = stream_poll;
  stream->get = get;
  stream->put = put;
  stream->frame = frame;
  stream->capacity = capacity;
  return &stream->base;
}
