// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Frames as JSON text: the packager that converts a frame between the JSON text of the paradigm and the CBOR bytes that
// the core reads and writes. The core and its table are used unchanged: an ether whose medium carries text calls
// portal_json_to_frame on each frame that arrives, before portal_arrive, and portal_frame_to_json in its etherSend. So
// one core serves links that carry text and links that carry bytes at the same time, and everything inside the library
// works with values as bytes.
//
// portals_json.c implements it with no heap, no mutable static data and no recursion, so every function can run on
// several threads at the same time. It never reads outside its input, and never writes beyond the writer's capacity.
// It needs the core's cbor.c, and strtod and snprintf from the C library.
//
// Each function writes to a writer from portals.h, which keeps counting after its capacity is reached: the result fits
// if `length <= capacity`, and a writer with a capacity of 0 only counts. The count does not depend on the capacity.
// When a function returns false, the writer does not hold a valid result.
//
// JSON is read strictly, as RFC 8259 defines it. A string that contains an unescaped control character, or bytes that
// are not valid UTF-8, is not JSON. Text nested deeper than 1024 levels, or than twice PORTAL_JSON_DEPTH if that is
// more, is rejected in the same way. This limit is higher than the one for a value, PORTAL_JSON_DEPTH, so that a payload
// from a side with a higher limit fails only its call, and the connection stays open. If a key appears more than once in
// a frame, an entry or an error, its last value is used.
//
// VALUES
//
// A value is a payload, or the result of a call: any JSON value as text, any CBOR value as bytes.
//
//   - Text to bytes: null, true and false as themselves; a string as a text string; an array as a list; an object as a
//     map with all of its members, in their order. Every length is definite. A number written as an integer from
//     -18446744073709551616 to 18446744073709551615 is that integer, in its shortest form. Any other number is read as
//     a 64-bit float, and written as an integer if it has no fractional part and is in that range, or else as a 64-bit
//     float. -0 is 0. In a string, every escape is decoded: a surrogate pair becomes one character, and an unpaired
//     surrogate becomes U+FFFD.
//   - Bytes to text: an integer of any size as its digits; a 16-bit, 32-bit or 64-bit float as the shortest decimal
//     that reads back as the same 64-bit float, formatted the way JavaScript formats a number, and a NaN or an infinity
//     as null; a text string as a string; a byte string as an array of its bytes; a list as an array; a map whose keys
//     are all text strings as an object, with its members in the same order. The text is compact: no whitespace.
//   - A value is not converted, in either direction, if it is nested deeper than PORTAL_JSON_DEPTH levels, 64 by
//     default, and a value in text is not converted if it holds a number too large for a 64-bit float. A value in
//     bytes has no JSON form, and is not converted, if it holds a text string that is not valid UTF-8, a map key that
//     is not a text string, a tag, undefined, a simple value other than false, true and null, or an indefinite
//     length, or if bytes are left over after the value.

#ifndef PORTALS_JSON_H
#define PORTALS_JSON_H

#include "portals.h"

#ifdef __cplusplus
extern "C" {
#endif

// How many levels deep lists and maps can be nested in a value that is converted: a number from 2 to 16384. To set
// another number than 64, define it when you compile portals_json.c, for example with -DPORTAL_JSON_DEPTH=128. While
// a value is converted, each level uses stack space: two size_t from text to bytes, and one from bytes to text.
#ifndef PORTAL_JSON_DEPTH
#define PORTAL_JSON_DEPTH 64
#endif

// The largest size of a result, for a buffer that holds any result. Both bounds hold for a frame and for a value.
// The text converted from n bytes is at most 15 * n bytes long: a 6-byte entry, a reply whose payload has no JSON form,
// becomes 88 characters and a comma.
#define PORTAL_JSON_TEXT_SIZE(n) (15 * (size_t)(n))
// The bytes converted from n bytes of text are at most 3 * n bytes long: a 3-character number, such as 1.5, becomes a
// 64-bit float, which takes 9 bytes.
#define PORTAL_JSON_FRAME_SIZE(n) (3 * (size_t)(n))

// Unpacks a frame that arrived as JSON text: writes the same frame to `frame`, as the bytes that the core reads.
// Returns false if the text is not a frame: it is not JSON, it is not an object, its `from` or its `to` is not an id,
// or it has neither `v` nor exactly one of `queue` and `error`. Any other text is a frame, even if parts of it cannot be
// read: each such part is written, at the same position, as bytes that the core cannot read, so the core decides what
// the paradigm's rules require for it. An unknown key in a frame, an entry or an error is ignored, and a code that is
// not one of the five codes is read as failed.
// A payload that cannot be converted is not such a part. The core accepts its entry, and the payload is the one byte FF,
// which is not a CBOR value: every function that reads a value fails on it, and the connection stays open.
// An object with the key `v`, whatever the value of the key is, is a frame of another version. It is written as bytes
// that the core reads as such a frame, with its two ids, and nothing else in it is converted.
bool portal_json_to_frame(portal_bytes text, portal_writer *frame);

// Packs a frame that the core built, as JSON text. Returns false if the bytes are not a frame of version 1, as determined
// by portal_cbor_unpack, if a piece of a connection frame cannot be read, or if the name or the payload of a call has no
// JSON form. A reply whose payload has no JSON form is written as an error reply instead, with the code failed and the
// message "the value has no JSON form". The ended frame is written as the core reads it, so its code is failed if the
// code cannot be read, and a message that cannot be read, or is not valid UTF-8, is omitted, as it is in an error
// reply.
bool portal_frame_to_json(portal_bytes frame, portal_writer *text);

// These two convert one value, a payload or a call's result, between JSON text and bytes. Each returns false if the
// value cannot be converted to the other form.
bool portal_json_to_value(portal_bytes text, portal_writer *value);
bool portal_value_to_json(portal_bytes value, portal_writer *text);

#ifdef __cplusplus
}
#endif

#endif
