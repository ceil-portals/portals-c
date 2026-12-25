# Portals in C

Portals lets one compute environment reach another: a browser page, a server, a phone app, a microcontroller. One side exposes actions under a name, and the other enters that name and calls them. The two sides can talk over a radio, a wire, Bluetooth or a pipe, and each call ends with a value or an error. These libraries implement Portals in C for small devices: no heap, no clock, no threads, and every size is fixed at build time. They comply with CEIL Portals, version 1.

## The folders

| Folder | Description |
| --- | --- |
| [`core`](core) | The portals core: frames, connections and calls. The other libraries are built on it |
| [`space`](space) | Spaces, the standard type for what you expose: named properties that are read with `get`, written with `set`, called with `call`, described by `schema`, and observed with `observe` |
| [`ether`](ether) | The ether, which carries the frames: the interface every ether has, how to plug one into a core, and the stream ether, for a pipe or a serial port |
| [`ether-ble`](ether-ble) | The Bluetooth LE ether, and its port for Zephyr |
| [`packager-json`](packager-json) | The JSON packager: converts a frame between JSON text and the bytes that the core reads and writes, for an ether whose medium carries text |

The README in each folder documents its complete API.

## Minimal examples

Both examples run on a desktop computer over stdin and stdout, with the stream ether, and exit when their input ends. These two functions are all the medium code they need, and a third one reads the computer's clock:

```c
#include "ether-stream.h"
#include <poll.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static bool ended; // stdin ended

static int get(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms) {
  struct pollfd in = { 0, POLLIN, 0 };
  if (poll(&in, 1, wait_ms) <= 0) return 0; // nothing arrived within wait_ms
  ssize_t count = read(0, into, size);
  ended = count <= 0;
  return ended ? -1 : (int)count; // a negative value means the stream closed
}

static void put(ether_stream *stream, const uint8_t *bytes, size_t length) {
  write(1, bytes, length);
}

static uint32_t now(void) { // the time in milliseconds
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return (uint32_t)time.tv_sec * 1000 + (uint32_t)(time.tv_nsec / 1000000);
}
```

The first exposes an action, `hello`, under the name `greeter`:

```c
static portal_code hello(const portal_event *call, portal_writer *answer, const void *context) {
  portal_write_text(answer, "hello");
  return PORTAL_OK;
}

static const portal_action actions[] = { { "hello", hello } };
static const portal_api api = ETHER_API(portal_anyone, arc4random);
static portals_core core;
static ether_stream stream;
static uint8_t frame[512];

int main(void) {
  ether *e = ether_stream_init(&stream, get, put, frame, sizeof frame);
  ether_plug(e, &core, &api);
  portal_expose(&core, "greeter", "says hello", PORTAL_ACTIONS(actions), NULL);
  while (!ended) ether_step(e, now(), 1000);
}
```

The second exposes a space, `thermostat`, with a temperature that can be read and a target that can be read and set:

```c
#define PORTAL_SPACE_SHORT_NAMES
#include "portals_space.h"

static int32_t celsius = 18, target = 21;

PORTAL_SPACE(thermostat,
    NUMBER(.key = "celsius", .at = &celsius, .unit = "°C"),
    NUMBER(.key = "target", .at = &target, .unit = "°C", .writable = true));

static const portal_api api = ETHER_API(portal_anyone, arc4random);
static portals_core core;
static ether_stream stream;
static uint8_t frame[512];

int main(void) {
  ether *e = ether_stream_init(&stream, get, put, frame, sizeof frame);
  ether_plug(e, &core, &api);
  portal_expose(&core, "thermostat", "a thermostat", portal_space_actions, &thermostat);
  while (!ended) ether_step(e, now(), 1000);
}
```

A visitor that enters `thermostat` and calls `get` with the path `[]` gets the reply `{ "celsius": 18, "target": 21 }`, and a call to `set` with `[["target"], 22]` changes the variable `target`. On a device, the same program runs over the device's own ether, such as the Bluetooth LE one, with the device's own source of random bits.

## Access control

Nobody is accepted unless you allow it. The first function of the table, `allow`, is called for every call into what you expose, starting with the call that enters, and returns whether that caller may make that call. `portal_anyone` accepts everyone, and the two programs above use it on purpose. If you provide no `allow`, as in `ETHER_API(NULL, arc4random)`, nobody can enter: every call into what you expose is rejected with `denied`.

## Build-time limits

Set each one with `-D`, with the same value for every file of the build.

| Limit | Default | Description |
| --- | --- | --- |
| `PORTAL_MAX_EXPOSED` | 2 | Names one core can expose at the same time |
| `PORTAL_MAX_CONNECTIONS` | 4 | Connections at the same time, hosted and entered combined |
| `PORTAL_FRAME_SIZE` | 256 | The largest frame a core sends |
| `PORTAL_QUEUE_SIZE` | `PORTAL_FRAME_SIZE` | Bytes of unacknowledged calls and replies, per connection |
| `PORTAL_ID_SIZE` | 36 | The longest visitor id a core can store; by default the longest id the frames allow. An id is 1 to 36 characters, each a single byte from `!` to `~` |
| `PORTAL_QUIET_TICKS` | 8 | Calls of `portal_tick` without a frame from a visitor, after which its connection is quiet |
| `PORTAL_SPACE_MAX_INPUTS` | 8 | The maximum number of values that a function of a space accepts as input |
| `PORTAL_SPACE_MAX_OBSERVATIONS` | 4 | The maximum number of observations that a space has at the same time |
| `PORTAL_SPACE_PATH_SIZE` | 64 | The largest path, in bytes, that a change notification of a space carries |
| `ETHER_BLE_MAX_LINKS` | 1 | Bluetooth connections served at the same time |
| `ETHER_BLE_FRAME_SIZE` | 512 | The largest frame the Bluetooth LE ether accepts |
| `ETHER_BLE_PACKET_SIZE` | 244 | The largest packet it sends |
| `ETHER_BLE_MAX_WAITING` | 8 | Packets that can wait for the core's thread, in the Zephyr port |

With the defaults, one core uses 1,672 bytes of RAM, and its code is 7,361 bytes on a Cortex-M33.

## Build and test

`make test` tests the core and the JSON packager against the paradigm's test cases, so [the paradigm's repository](https://github.com/ceil-portals/portals-paradigm) must be next to this one, as `../portals-paradigm`, or in the folder you specify with `PARADIGM=`.

```sh
make test       # runs the tests of every library, under the sanitizers
make fuzz       # runs a libFuzzer program for each function that reads frames
make analyze    # runs the compiler's static analyzer on every source file in the src folders, and fails if it reports anything
make clean
```

`make test` includes a fuzz test of each function that reads frames. It uses mutated copies of the paradigm's test cases, the same ones in every run, and `INPUTS=` sets their number for each function (default: 10000). `make fuzz` needs a clang with the libFuzzer runtime, which the clang of Xcode does not have, and runs each program for 30 seconds, or for the time you specify with `FUZZ_SECONDS=`. `make analyze` uses the analyzer of Clang or of GCC, depending on `CC`.

Each folder has `make test` and `make clean` for its own library. `core`, `ether`, `ether-ble` and `packager-json` also have `make fuzz`, and `core`, `ether` and `ether-ble` have `make size`, which builds for a Cortex-M33 and needs a clang with ARM targets. The tests need a C compiler and make. Build output goes to each folder's `build/`, or, with `BUILD=`, to one folder per library inside the folder you specify. The frames are those of the paradigm, version 1, and the test cases are read from its `examples.txt`.

## Adding it to your build

| Feature | Add to the build | Include |
| --- | --- | --- |
| Exposing and entering | `core/src/portals.c`, `core/src/cbor.c` | `portals.h` |
| A space | The files for exposing and entering, and `space/src/portals_space.c` | `portals_space.h` |
| An ether | The files for exposing and entering, and `ether/src/ether.c` | `ether.h` |
| The stream ether | The files for an ether, and `ether/src/ether-stream.c` | `ether-stream.h` |
| Bluetooth LE | The files for an ether, and `ether-ble/src/ether-ble.c` | `ether-ble.h` |
| Bluetooth LE on Zephyr | The files for Bluetooth LE, and `ether-ble/zephyr/ether-ble-zephyr.c` | `ether-ble-zephyr.h` |
| Frames as JSON text, for an ether whose medium carries text | The files for exposing and entering, and `packager-json/src/portals_json.c` | `portals_json.h` |

Add each library's `src` folder to the include path, and also `ether-ble/zephyr` for the Zephyr port. The code is C99, and from the C library the core needs only `memcpy`, `memmove`, `memcmp` and `strlen`. The JSON packager also needs `strtod` and `snprintf`. A space on its own, without the core's connections, needs only `core/src/cbor.c` alongside `space/src/portals_space.c`.

## Licence

MIT, see [LICENSE](LICENSE). Every source file states this in its first two lines.

The licence does not grant the right to use the name CEIL Portals, a trademark of ceil.dev. [The paradigm's `TRADEMARK.md`](https://github.com/ceil-portals/portals-paradigm/blob/main/TRADEMARK.md) explains when a program may state that it complies with CEIL Portals.
