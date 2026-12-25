# The JSON packager

A small C library for frames as JSON text. The paradigm defines each frame as bytes and as JSON text, and the text is how frames travel over HTTP. The library converts a frame between that text and the bytes that the portals core in `../core` reads and writes. The core, its table and your actions keep working with bytes, so one core can serve links that carry text and links that carry bytes at the same time.

The library uses no heap, and needs `strtod` and `snprintf` from the C library.

## Files

| File | Description |
| --- | --- |
| `src/portals_json.h` | The whole API: the four functions that convert a frame or a value between JSON text and CBOR bytes |
| `src/portals_json.c` | The JSON packager, used by an ether. The core does not need it |
| `tests/json.c` | Tests the JSON packager, including against the paradigm's test cases and through a core |
| `tests/nesting.c` | Tests payloads of deeply nested arrays and maps, at the limits of the nesting and beyond them |
| `tests/heads.c` | Tests the heads of lists and maps at the item counts where a head gets longer, also in a buffer that is too small |
| `tests/fuzz.c` | The fuzz test of the four functions, with the inputs of `tests/fuzz.h` in `../core` |
| `tests/convert.c` | `convert`, a command-line tool for testing the JSON packager from other programs. It converts each line of its input with the packager |
| `Makefile` | `make test` and `make fuzz` |

## Usage

Add `src/portals_json.c` to your build with the core's `src/portals.c` and `src/cbor.c`, with both `src` folders on the include path, and include `portals_json.h`. Without the core's connections, the packager needs only the core's `src/cbor.c`.

| Function | Description |
| --- | --- |
| `portal_json_to_frame(text, &frame)` | Unpacks a frame that arrived as JSON text into the bytes that the core reads. Returns false if the text is not a frame |
| `portal_frame_to_json(frame, &text)` | Packs a frame that the core built into JSON text. Returns false if the bytes are not a frame of version 1, or if a call in it has no JSON form |
| `portal_json_to_value(text, &value)` | Converts one value, such as a payload, from JSON text to bytes |
| `portal_value_to_json(value, &text)` | Converts one value from bytes to JSON text |

In an ether whose medium carries text, call them for each frame: `portal_json_to_frame` on arrival, before `portal_arrive`, and `portal_frame_to_json` in your `etherSend`:

```c
static void http_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  uint8_t text[PORTAL_JSON_TEXT_SIZE(PORTAL_FRAME_SIZE)];
  portal_writer w = PORTAL_WRITER(text);
  if (portal_frame_to_json((portal_bytes){ frame, length }, &w)) http_respond(link, text, w.length);
}

uint8_t frame[PORTAL_JSON_FRAME_SIZE(sizeof body)]; // `body` holds the text that arrived
portal_writer w = PORTAL_WRITER(frame);
if (portal_json_to_frame((portal_bytes){ body, length }, &w)) {
  portal_arrival arrival = portal_arrive(link, who, frame, w.length);
  arrival.piece.only_responds = true; // a server over HTTP can send only in the response to a request
  portal_event event;
  while (portal_next(&core, &arrival, &event)) handle(&event);
}
```

If no request is open on the link, `http_respond` drops the text. With `only_responds` set, the core sends the same calls and replies in the response to the visitor's next request.

Each function writes to one of the core's writers, a `portal_writer`, which keeps counting after its capacity is reached. `PORTAL_JSON_TEXT_SIZE(n)` and `PORTAL_JSON_FRAME_SIZE(n)` are the largest result sizes for n bytes of input, so a buffer of that size always holds the result: up to 15 bytes of text for each byte of a frame, and up to 3 bytes of a frame for each byte of text.

## Values

A payload is any JSON value as text, and any CBOR value as bytes. When text is converted to bytes, a number written as an integer from -18446744073709551616 to 18446744073709551615 stays an integer. Any other number is read as a 64-bit float, and is written as an integer if it has no fractional part and is in that range (so `1.0` becomes 1), or else as a 64-bit float. When bytes are converted to text, a float becomes the shortest decimal that reads back as the same float, a byte string becomes an array of its bytes, and NaN and the infinities become `null`. Some values have no JSON form: a map key that is not a text string, a tag, `undefined` and the simple values other than `false`, `true` and `null`, an indefinite length, a text string that is not valid UTF-8, and lists and maps nested deeper than `PORTAL_JSON_DEPTH` levels, which is 64 unless you define another number when you compile `portals_json.c`. A reply whose payload has no JSON form is written as the error `failed`, with the message `the value has no JSON form`.

## Parts that cannot be read

A part of a text frame that cannot be read, such as a `sync` that is not a number or an entry with no `index`, is written, at the same position, as bytes that the core cannot read. So the core decides what the paradigm's rules require, just as it does for a frame that arrives as bytes. `src/portals_json.h` and the top of `src/portals_json.c` describe every case.

A payload that cannot be converted, because it is nested deeper than `PORTAL_JSON_DEPTH` levels or contains a number too large for a 64-bit float, does not end the connection. The core accepts its entry, and the payload is the single byte `FF`. That is not a CBOR value, so every function that reads a value fails on it, and the reader's `at` is `NULL` after that:

- **In a call**, the action runs. If it reads its payload, it returns the error that it returns for any payload it cannot read, such as `PORTAL_FAILED`. An action that does not read its payload runs as usual.
- **In a reply**, you get `PORTAL_REPLY` with the code `PORTAL_OK` and a value that you cannot read. Treat the call as failed.

## Frames of another version

An object with the key `v` is a frame of another version, whatever the value of the key is. If its `from` and its `to` are ids, `portal_json_to_frame` converts it to bytes that the core reads as a frame of another version, with the two ids and nothing else. So the core handles it like such a frame that arrives as bytes, as [the core's README](../core/README.md#usage) describes. The core never sends one, and `portal_frame_to_json` returns false for it.

## Testing

```sh
make test        # runs the tests under the sanitizers, then the convert tool on one frame, and a fuzz test of the four functions
make test V=1    # the same, showing every test
make fuzz        # runs the checks of the fuzz test with libFuzzer
```

The fuzz test passes mutated copies of the paradigm's test cases to each function, the same ones in every run. `INPUTS=` sets their number for each function (default: 10000). `make fuzz` needs a clang with the libFuzzer runtime, and runs for 30 seconds for each function, or for the time you specify with `FUZZ_SECONDS=`.

The tests include the paradigm's test cases, so [the paradigm's repository](https://github.com/ceil-portals/portals-paradigm) must be next to this repository, as `../../portals-paradigm` from this folder, or in the folder you specify with `PARADIGM=`.

`make test` also builds `build/convert`, which converts each line of its standard input: `convert to-frame` reads lines of JSON text and prints each frame as hex, `convert to-json` does the reverse, and `convert value-to-bytes` and `convert value-to-json` do the same for one value. It prints `-` for a line if the function returns false.

The tests need a C compiler. Build output goes to `build/`, or to the folder you specify with `BUILD=`.
