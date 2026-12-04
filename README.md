# Portals in C

Portals lets one program call the functions of another by name, over a radio, a wire, Bluetooth or a pipe. A program exposes actions under a name, another enters that name and calls them, and each call ends with a value or an error. These libraries are portals in C, made for small devices: no heap, no clock, no threads, and every size fixed at build time. They comply with CEIL Portals, version 1.

## The folders

| Folder | What it is for |
| --- | --- |
| [`core`](core) | The portals core: frames, connections and calls. The other three stand on it |
| [`env`](env) | The env, the standard type of what is exposed: properties by name, read with `get`, written with `set`, called with `call`, and described by `schema` |
| [`ether`](ether) | What carries the frames: the shape every ether has, how one is plugged into a core, and the stream ether, for a pipe or a serial port |
| [`ether-ble`](ether-ble) | The Bluetooth LE ether, and its port for Zephyr |

The README of each folder has the whole of its API.

## The smallest programs

Both run on a desk computer, over stdin and stdout, with the stream ether, and end when their input ends. These two functions are all of their medium:

```c
#include "ether-stream.h"
#include <poll.h>
#include <stdlib.h>
#include <unistd.h>

static bool ended; // stdin ended

static int get(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms) {
  struct pollfd in = { 0, POLLIN, 0 };
  if (poll(&in, 1, wait_ms) <= 0) return 0; // nothing came in that time
  ssize_t count = read(0, into, size);
  ended = count <= 0;
  return ended ? -1 : (int)count; // below 0: the stream closed
}

static void put(ether_stream *stream, const uint8_t *bytes, size_t length) {
  write(1, bytes, length);
}
```

One that exposes an action, `hello`, under the name `greeter`:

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
  while (!ended) ether_step(e, 1000);
}
```

One that exposes an env, `thermostat`, with a temperature to read and a target to read and set:

```c
#define PORTAL_ENV_SHORT_NAMES
#include "portals_env.h"

static int32_t celsius = 18, target = 21;

PORTAL_ENV(thermostat,
    NUMBER(.key = "celsius", .at = &celsius, .unit = "°C"),
    NUMBER(.key = "target", .at = &target, .unit = "°C", .writable = true));

static const portal_api api = ETHER_API(portal_anyone, arc4random);
static portals_core core;
static ether_stream stream;
static uint8_t frame[512];

int main(void) {
  ether *e = ether_stream_init(&stream, get, put, frame, sizeof frame);
  ether_plug(e, &core, &api);
  portal_expose(&core, "thermostat", "a thermostat", portal_env_actions, &thermostat);
  while (!ended) ether_step(e, 1000);
}
```

A visitor that enters `thermostat` and calls `get` with the path `[]` is answered `{ "celsius": 18, "target": 21 }`, and `set` with `[["target"], 22]` changes the variable `target`. On a device the same program runs over its own ether, such as the Bluetooth LE one, with the device's own source of random bits.

## Who gets in

Nobody, unless the program says so. The first function of the table, `allow`, is asked for every call into what the program exposes, entering first, and answers whether that caller may make that call. `portal_anyone` lets everyone in, and the two programs above name it on purpose. A program that gives no `allow`, `ETHER_API(NULL, arc4random)`, exposes to nobody: every call into what it exposes is answered `denied`.

## The limits a build sets

Each is set with `-D`, the same for every file of the build.

| Limit | Default | What it bounds |
| --- | --- | --- |
| `PORTAL_MAX_EXPOSED` | 2 | Names one core exposes at once |
| `PORTAL_MAX_CONNECTIONS` | 4 | Connections at once, hosted and entered together |
| `PORTAL_FRAME_SIZE` | 256 | The largest frame a core sends |
| `PORTAL_QUEUE_SIZE` | `PORTAL_FRAME_SIZE` | Bytes of calls and replies not confirmed yet, per connection |
| `PORTAL_ID_SIZE` | 36 | The longest visitor id a core holds; by default the wire's bound. An id is 1 to 36 characters, each one byte from `!` to `~` |
| `PORTAL_QUIET_TICKS` | 8 | Calls of `portal_tick` without a frame from a visitor, after which its connection is quiet |
| `PORTAL_ENV_MAX_INPUTS` | 8 | The most values an env's function takes |
| `ETHER_BLE_MAX_LINKS` | 1 | Bluetooth connections served at once |
| `ETHER_BLE_FRAME_SIZE` | 512 | The largest frame the Bluetooth LE ether takes |
| `ETHER_BLE_PACKET_SIZE` | 244 | The largest packet it sends |
| `ETHER_BLE_MAX_WAITING` | 8 | Packets that wait for the core's thread, in the Zephyr port |

At the defaults one core takes 1,672 bytes of RAM, and its code is 6,936 bytes on a Cortex-M33.

## Build and test

`make test` holds the core to the paradigm's cases, so [the paradigm's repository](https://github.com/ceil-portals/portals-paradigm) has to stand beside this one, as `../portals-paradigm`, or in the folder named with `PARADIGM=`.

```sh
make test    # the tests of every library, under the memory checkers
make clean
```

Each folder has the same two for itself, and `core`, `ether` and `ether-ble` also `make size`, which builds for a Cortex-M33 and needs a clang that has ARM targets. The tests need a C compiler and make. The built files go to each folder's `build/`, or to a folder for each library inside the one named with `BUILD=`. The frames are the paradigm's, version 1, and the cases are read from its `examples.txt`.

## Which files a project takes

| For | Add to the build | Include |
| --- | --- | --- |
| Exposing and entering | `core/src/portals.c`, `core/src/cbor.c` | `portals.h` |
| An env | and `env/src/portals_env.c` | `portals_env.h` |
| An ether | and `ether/src/ether.c` | `ether.h` |
| The stream ether | and `ether/src/ether-stream.c` | `ether-stream.h` |
| Bluetooth LE | and `ether-ble/src/ether-ble.c` | `ether-ble.h` |
| Bluetooth LE on Zephyr | and `ether-ble/zephyr/ether-ble-zephyr.c` | `ether-ble-zephyr.h` |

Each library's `src` folder goes on the include path, and `ether-ble/zephyr` with the Zephyr port. It is C99, and of the C library the core needs only `memcpy`, `memmove`, `memcmp` and `strlen`. An env alone, with nothing of the core's connections, takes only `core/src/cbor.c` beside it.

## Licence

MIT, in [LICENSE](LICENSE). Every source file says so in its first two lines.

The licence does not give the name CEIL Portals, a trademark of ceil.dev. [The paradigm's `TRADEMARK.md`](https://github.com/ceil-portals/portals-paradigm/blob/main/TRADEMARK.md) says when a program may say it complies with CEIL Portals.
