# An ether, in C

An ether carries the frames of the portals core in `../core` over a medium: a radio, a wire, Bluetooth, memory. Every ether has the same four functions, whatever its medium, and two of them are optional. This page is for you if you plug an ether into a core, or if you write one.

## The four functions

```c
struct ether {
  void (*listen)(ether *e, portal_bytes id, uint32_t link);   // or NULL
  void (*unlisten)(ether *e, portal_bytes id, uint32_t link); // or NULL
  void (*send)(ether *e, uint32_t link, const uint8_t *frame, size_t length);
  bool (*poll)(ether *e, int32_t wait_ms);
  portals_core *core;                                            // set by ether_plug
  void (*handle)(const portal_event *event, portals_core *core); // set by ether_on_event
};
```

| Function | Description | Called by |
| --- | --- | --- |
| `listen(e, id, link)` | Starts listening for frames addressed to `id`, on `link`, or on every link if `link` is 0 | The core: in `portal_expose`, with the name and link 0, and in `portal_enter`, with the visitor's own id and the link it enters through |
| `unlisten(e, id, link)` | Stops listening for frames addressed to `id` on `link` | The core: in `portal_unexpose`, and when one of its own visits ends |
| `send(e, link, frame, length)` | Sends one frame on a link | The core, for every frame it sends |
| `poll(e, wait_ms)` | Checks the medium, waiting at most `wait_ms`, and passes on what arrived. Returns true if something arrived | Your loop |

`listen` and `unlisten` are for a medium that is shared with other peers, or that the ether leaves idle while there is nothing to listen for, as the Bluetooth LE ether does. The first `listen` starts the ether, and after the last `unlisten` it releases its medium. While nothing is listened for, its `poll` passes nothing on, and anything that arrives in the meantime is lost.

An ether whose medium carries frames only for this end, such as a pipe or a serial port, has nothing to do there and leaves both NULL. It passes every frame that arrives to the core, and the core responds to a frame it does not know with the ended frame and `gone`.

What an ether guarantees:

- A frame arrives whole, or not at all.
- `send` sends or copies the frame before it returns. The frame is the core's own buffer.

## Plugging an ether into a core

Add `src/ether.c` to your build with the core's `src/portals.c` and `src/cbor.c`, with both `src` folders on the include path and the same limits for all three, and include `ether.h`.

```c
static const portal_api api = ETHER_API(portal_anyone, arc4random);
static portals_core core;

ether_plug(e, &core, &api); // before the core is used
portal_expose(&core, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
for (;;) ether_step(e, 1000);
```

`e` is an ether, such as the stream ether below or the one in `../ether-ble`. `ETHER_API(allow, random)` is the core's complete table, made from the two functions that you provide: `allow`, which decides who is accepted, and `random`, which returns 32 random bits. Both arguments must be given; omitting one is a compile error. `portal_anyone` accepts everyone, `NULL` for `allow` denies everyone, and a platform's own source of random bits, such as `arc4random`, can be used directly. The table's three ether members, `etherSend`, `etherListen` and `etherUnlisten`, are `ETHER_MEMBERS`, and they reach the ether through the core's `ether` field.

`ether_plug` sets the core's table, keeps the ether in the core's `ether` field, and makes the ether pass what arrives to this core. The core's `context` remains yours: `ether_plug` does not touch it. It returns false, and does nothing, if any member of the table except `allow` is not set. The core handles calls into a name exposed with actions itself, as described in `../core`.

`ether_on_event(e, handle)` sets a callback that is called with each event of the core, one at a time: `PORTAL_OPEN`, `PORTAL_CLOSE`, `PORTAL_REPLY`, and a `PORTAL_CALL` that no action handles. If you only expose names with actions, you do not need one.

`ether_step(e, wait_ms)` is one iteration of the loop: it polls the ether for at most `wait_ms`, and if nothing arrived it marks unacknowledged entries to be resent; then it sends what is queued. So `wait_ms` is also how long a silence lasts before unacknowledged entries are resent: one second in the example above.

The loop is all that a core needs to run. Everything happens inside `poll`, in the thread that runs the loop.

## A stream ether

`src/ether-stream.c` is an ether over a byte stream that carries frames only for this end, such as a pipe or a serial port. Each frame is prefixed with its length as a 2-byte big-endian integer, and the stream is one link, `ETHER_STREAM_LINK`. You provide two functions and a buffer for incoming frames: `get` reads the bytes that arrived, waiting at most `wait_ms` for the first byte, and `put` writes bytes. Over a pipe, with stdin and stdout:

```c
static bool ended; // stdin ended

static int get(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms) {
  struct pollfd in = { 0, POLLIN, 0 };
  if (poll(&in, 1, wait_ms) <= 0) return 0; // nothing arrived in that time
  ssize_t count = read(0, into, size);
  ended = count <= 0;
  return ended ? -1 : (int)count; // a negative value means the stream closed
}

static void put(ether_stream *stream, const uint8_t *bytes, size_t length) {
  if (!ended) write(1, bytes, length);
}

static ether_stream pipe_end;
static uint8_t frame[1024]; // the largest frame accepted

ether *e = ether_stream_init(&pipe_end, get, put, frame, sizeof frame);
ether_plug(e, &core, &api);
portal_expose(&core, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
while (!ended) ether_step(e, 100);
```

`get` returns a negative value when the stream has closed: a partly read frame is dropped, and the link ends with the message `the stream closed`. A poll passes on at most one frame, and a frame longer than the buffer, or an empty frame, is skipped. A frame of more than 65,535 bytes is not sent. The stream ether has no `listen` and no `unlisten`, so every frame goes to the core. `who` is the sender's identity, as reported by the ether: a number, 0 unless you set it. `context` is yours. Add `src/ether-stream.c` to the build next to `src/ether.c`, and include `ether-stream.h`.

## Writing an ether

An ether is a struct whose first member is an `ether`, with its functions set, so that the `ether *` its functions receive points to the struct itself. Its `poll` passes on what arrived with two calls, and sends nothing itself: the loop's `ether_step` does.

| Call | When |
| --- | --- |
| `ether_receive(e, link, who, frame, length)` | A complete frame arrived on a link. It goes through the core, and each event goes to your `handle`, if you set one. `who` is the sender's identity, as reported by the ether: a number, or 0 if the ether identifies nobody |
| `ether_ended(e, link, why)` | A link has ended. Every connection the core holds on it ends with `gone` and the message `why`, nothing is sent for it, and each close goes to your `handle`, if you set one |

A frame passed to `ether_receive` is read in place, so it must stay there until the call returns.

## Sizes

Measured with `make size` on a Cortex-M33, optimised for size: `ether.c` is 336 bytes of code, and an `ether` takes 24 bytes of RAM, inside the ether that contains it. The stream ether, `ether-stream.c`, adds 304 bytes of code, and an `ether_stream` takes 56 bytes of RAM, plus your buffer for a frame.

## Testing

```sh
make test   # two programs under the sanitizers: a second ether in memory under two cores, and the stream ether
make size   # code size and RAM on a Cortex-M33
```

The first program's ether exists only in that program: a list of frames in each direction, a frame that can be lost, and a link that can end. A host and a visitor run the loop above over it, one step at a time. The second connects a host and a visitor, each over a stream ether, through a pipe in memory whose bytes it can hold back, release one byte at a time, add to, and close. Each program prints one line per test, and exits with status 1 if any test fails.

The tests need a C compiler, and `make size` needs a clang with ARM targets. The build output goes to `build/`, or to the folder set with `BUILD=`.
