# An ether, in C

An ether carries the frames of the portals core of `../core` over a medium: a radio, a wire, Bluetooth, memory. Every ether has the same four functions, whatever its medium, and two of them it may leave out. This page is for someone who plugs an ether into a core, and for someone who writes one.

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

| Function | What it does | Who calls it |
| --- | --- | --- |
| `listen(e, id, link)` | Frames addressed to `id` are wanted from now on, on `link`, or on every link when it is 0 | The core: at `portal_expose`, with the name and link 0, and at `portal_enter`, with the visitor's own id and the link it enters through |
| `unlisten(e, id, link)` | And no longer | The core: at `portal_unexpose`, and when a visit of its own ends |
| `send(e, link, frame, length)` | Carries one frame out on a link | The core, with every frame that leaves |
| `poll(e, wait_ms)` | Looks at the medium, waiting at most `wait_ms`, and hands on what arrived. True: something arrived | The program's loop |

`listen` and `unlisten` are for a medium that is shared with other ends, or that the ether lets rest while nothing is listened for, as the Bluetooth LE ether does. The first `listen` starts the ether, and after the last `unlisten` it lets its medium go. While nothing is listened for, its `poll` hands nothing on, and what arrives meanwhile is gone.

An ether whose medium carries frames for this end alone, such as a pipe or a serial port, has nothing to do there and leaves both NULL. It hands every frame that arrives to the core, and the core answers what it does not know with the ended frame and gone.

What an ether promises:

- A frame arrives whole, or not at all.
- `send` has sent the frame, or copied it, before it returns. The frame is the core's own buffer.

## Plugging an ether into a core

Add `src/ether.c` to the build with the core's `src/portals.c` and `src/cbor.c`, with both `src` folders on the include path and the same limits for all three, and include `ether.h`.

```c
static const portal_api api = ETHER_API(portal_anyone, arc4random);
static portals_core core;

ether_plug(e, &core, &api); // before the core is used
portal_expose(&core, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
for (;;) ether_step(e, 1000);
```

`e` is an ether, such as the stream ether below or the one of `../ether-ble`. `ETHER_API(allow, random)` is the whole table of the core from the two functions that are the program's own: who may come in, and 32 random bits. A function left out does not build. `portal_anyone` lets everyone in, `NULL` for `allow` lets nobody in, and a platform's own source of random bits, such as `arc4random`, fits as it is. The table's three ether members, `etherSend`, `etherListen` and `etherUnlisten`, are `ETHER_MEMBERS`, and they reach the ether through the core's `ether`.

`ether_plug` gives the core its table, keeps the ether in the core's `ether`, and hands what arrives to this core. The core's `context` stays the program's own: `ether_plug` does not touch it. It answers false, and does nothing, when a member of the table but `allow` is not set. The core answers the calls into a name exposed with actions itself, as `../core` says.

`ether_on_event(e, handle)` tells the program what happens to the core, one event at a time: `PORTAL_OPEN`, `PORTAL_CLOSE`, `PORTAL_REPLY`, and a `PORTAL_CALL` that no action answers. A program that only exposes names with actions needs none.

`ether_step(e, wait_ms)` is one turn of the loop: it polls the ether for at most `wait_ms`, and when nothing arrived it marks what is not confirmed to be said again, then it sends what waits. So `wait_ms` is also how long a silence lasts before what is not confirmed is said again: a second above.

The loop is all the driving a core needs. Everything happens inside `poll`, in the thread that runs the loop.

## A stream ether

`src/ether-stream.c` is an ether over a stream of bytes that carries frames for this end alone, such as a pipe or a serial port. A frame travels behind its length in two bytes, high byte first, and the stream is one link, `ETHER_STREAM_LINK`. The program gives two functions and a buffer for the frame that arrives: `get` reads what arrived, waiting at most `wait_ms` for the first byte, and `put` writes bytes. Over a pipe, stdin and stdout:

```c
static bool ended; // stdin ended

static int get(ether_stream *stream, uint8_t *into, size_t size, int32_t wait_ms) {
  struct pollfd in = { 0, POLLIN, 0 };
  if (poll(&in, 1, wait_ms) <= 0) return 0; // none came in that time
  ssize_t count = read(0, into, size);
  ended = count <= 0;
  return ended ? -1 : (int)count; // below 0: the stream closed
}

static void put(ether_stream *stream, const uint8_t *bytes, size_t length) {
  if (!ended) write(1, bytes, length);
}

static ether_stream pipe_end;
static uint8_t frame[1024]; // the largest frame taken

ether *e = ether_stream_init(&pipe_end, get, put, frame, sizeof frame);
ether_plug(e, &core, &api);
portal_expose(&core, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
while (!ended) ether_step(e, 100);
```

`get` answers below 0 when the stream closed: what was half read is dropped, and the link ends with the message `the stream closed`. A poll hands on one frame at most, and a frame longer than the buffer, or of no bytes, is passed over. A frame of more than 65,535 bytes is not sent. The stream ether has no `listen` and no `unlisten`, so every frame goes to the core. `who` is who the stream vouches for, 0 unless the program sets it, and `context` is the program's own. Add `src/ether-stream.c` to the build beside `src/ether.c`, and include `ether-stream.h`.

## Writing an ether

An ether is a struct whose first member is an `ether`, with its functions set, so that the `ether *` it is handed is its own. Its `poll` hands on what arrived with two calls, and sends nothing itself: the loop's `ether_step` does.

| Call | When |
| --- | --- |
| `ether_receive(e, link, who, frame, length)` | A whole frame arrived on a link. It goes through the core, and each event to the program's `handle`, when it gave one. `who` is who the medium vouches for, or 0 |
| `ether_ended(e, link, why)` | A link is over. Every connection the core holds on it ends with `gone` and the message `why`, nothing is sent for it, and each close goes to the program's `handle`, when it gave one |

A frame handed to `ether_receive` is read where it is, so it stays there until the call returns.

## Sizes

Measured with `make size` on a Cortex-M33, optimised for size: `ether.c` is 336 bytes of code, and an `ether` takes 24 bytes of RAM, in the ether that holds it. The stream ether, `ether-stream.c`, adds 304 bytes of code, and an `ether_stream` takes 56 bytes of RAM, besides the program's buffer for a frame.

## Check it

```sh
make test   # two programs under the memory checkers: a second ether in memory under two cores, and the stream ether
make size   # code size and RAM on a Cortex-M33
```

The first program's ether lives in that program only: a list of frames each way, a frame that can be lost, and a link that can end. A host and a visitor run the loop above over it, a step at a time. The second joins a host and a visitor, each over a stream ether, with a pipe in memory whose bytes it can hold back, give back a byte at a time, add to, and close. Each program prints one line for each thing it checked, and exits 1 when one is not right.

It needs a C compiler, and `make size` a clang that has ARM targets. The built files go to `build/`, or to the folder named with `BUILD=`.
