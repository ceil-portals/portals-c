# The portals core

The portals core for a small device: all of the protocol, with no heap, no clock and no threads. Every size is fixed at build time. A frame is read where it arrived and is never copied.

It complies with CEIL Portals, version 1, as [the portals paradigm](https://github.com/ceil-portals/portals-paradigm) states it, and `make test` holds it to the paradigm's cases, read from `examples.txt` in `../../portals-paradigm`, the paradigm's repository beside this one, or in the folder named with `PARADIGM=`. Its packager writes frames as CBOR. The portals libraries in Rust and Swift run this core, and the one in TypeScript writes and reads the same bytes with its packager `cbor`, so a program on any of them talks to a program on this one when both use the same packager and the same ether.

## Files

| File | What it is |
| --- | --- |
| `src/portals.h` | The whole API: the scope, the pieces of a frame, the program's calls |
| `src/portals.c` | The core. The list at its top names every member of the scope |
| `src/cbor.c` | The packager: frames as CBOR, and the helpers for values. The only file that knows the layout |
| `tests/test.c` | The checks |
| `tests/paradigm.c` | The core held to the paradigm's cases, read from the paradigm's `examples.txt` |
| `tests/size/string.h` | Stands in for the C library's header when `make size` builds for a bare processor |
| `Makefile` | `make test` and `make size` |

## Use it

Add `src/portals.c` and `src/cbor.c` to your build and include `src/portals.h`. It needs C99, four functions of the C library (`memcpy`, `memmove`, `memcmp` and `strlen`), and whatever the compiler uses to fill a record with zeros (`memset`, or on ARM `__aeabi_memclr4` from the compiler's own runtime).

The program makes a table of functions and a core, and gives the core its table at start:

```c
static const portal_api api = { .etherSend = radio_send, .etherListen = radio_listen, .etherUnlisten = radio_unlisten,
                                .allow = portal_anyone, .random = arc4random, PORTAL_CBOR, PORTAL_OPERATIONS };
static portals_core core;

core.api = &api; // at start, before the core is used
```

The table is given at start, not in the core's initialiser: `static portals_core core = { .api = &api };` would put the whole core, with all its room, in the program's initialised data, which a device keeps in flash as well. A core on an ether of `../ether` gets its table from `ether_plug`.

`PORTAL_OPERATIONS` brings the core's own functions and `PORTAL_CBOR` the packager. The program brings five:

| Function | What it does |
| --- | --- |
| `etherSend(link, frame, length, core)` | Sends a whole frame on a link. The frame is the core's own buffer, where it builds its next frame: send it or copy it before returning |
| `etherListen(id, link, core)` | From now on, frames addressed to `id` are for this core: a name it exposes (link 0, every link), or a visit of its own (the link it entered through). It is told before the first frame of that id leaves |
| `etherUnlisten(id, link, core)` | No longer: the name was taken back, or the visit ended |
| `allow(call, core)` | May this caller use this action. Asked for every call into what the core exposes, entering included. Without it, nobody gets in |
| `random()` | 32 bits nobody can guess, for a visitor's id and for the number a host counts from. It is the one function that does not take the core: the platform's own, such as `arc4random`, fits as it is |

Two come ready: `portal_anyone` is an `allow` that lets everyone in, for a program that means to, and `portal_unshared` is a listen and an unlisten that do nothing, for a medium that carries frames for this end alone.

A member left out is NULL, and the core jumps to address 0 when it reaches it: call `portal_complete(&api)` once at start, which is true when every member but `allow` is set. `ether_plug` does it for a core on an ether. `allow` alone may be left out: then every call into what the program exposes, `@enter` first, is answered with `denied`, and nobody gets in.

C++ can include the header. There the members of a table have to be given in the order of the struct, which is the order above, and that way of writing a table needs C++20.

Every function of the table but `random` takes the core last. The program's own data goes in the core's `context` (`core.context = &mine;`), and its functions read it with `getFromState(core, context)`. No library sets it: an ether of `../ether` keeps its own pointer in the core's `ether`.

A core exposes actions under a name, and enters what other cores expose. A connection joins a visitor and a host, the core that exposes what the visitor entered. A link is the medium's side, and one link can carry many connections.

On a link that carries frames for this end alone, the ether passes every frame on. On a medium shared with other ends, such as a bus, it passes on only the frames addressed to an id it was told to listen for. The core answers every frame of a connection it does not know with the ended frame, so the rest has to stay out.

A frame that arrived is handed over whole, and read one thing at a time:

```c
portal_arrival arrival = portal_arrive(link, who, frame, length);
portal_event event;
while (portal_next(&core, &arrival, &event)) handle(&event);
```

`who` is who the medium vouches for, as a number, or 0. Once per turn the program calls `portal_flush(&core)`, which sends one frame for each connection that has something to say. The whole loop is at the top of `src/portals.h`.

One caller at a time: nothing of a core is safe to call from two threads, or from an interrupt.

When a link is over, `portal_link_ended(&core, link, why, told)` ends every connection that the core holds on it, with `gone` and the message `why`, or none when it is `NULL`, and sends nothing for them. `told` is called with the `PORTAL_CLOSE` of each one the program is to hear of, and nobody is told when it is `NULL`. It is one pass over the core's places, so it ends even when the program enters again on that link while it is told. `ether_ended` of `../ether` calls it with the program's function for events.

## Actions under a name

The program exposes a set of actions, each a function with a name, under a name of its own, and the core answers every call into it: it runs the action the call names and replies with what the action gives.

```c
// Gives the temperature: { "celsius": 21 }. `rename_sensor` is written the same way.
static portal_code read_celsius(const portal_event *call, portal_writer *answer, const void *context) {
  (void)call, (void)context;
  portal_write(answer, PORTAL_MAP, 1);
  portal_write_text(answer, "celsius");
  portal_write(answer, PORTAL_UINT, 21);
  return PORTAL_OK;
}

static const portal_action sensor_actions[] = { { "read", read_celsius }, { "rename", rename_sensor } };
portal_expose(&core, "sensor", "a sensor", PORTAL_ACTIONS(sensor_actions), NULL);
```

`portal_expose(core, name, description, actions, context)` takes the name, what it is in words (or `NULL`), the actions, and a pointer of the program's own that each action is handed as `context`. The name, the description and the list are kept by pointer, so they stay where they are while the name is exposed. It answers false when the name is not an id, 1 to 36 characters each one byte from `!` to `~`, when every place is taken, when an action has no name or no function, or when the set's `check` says no.

An action reads the call: `call->body` is its payload and `call->who` who the medium vouches for. It writes its answer with the value writer, and what it returns is how the call ends:

| It returns | The reply |
| --- | --- |
| `PORTAL_OK` | The value it wrote, or no value when it wrote nothing |
| another code | That code, with the text it wrote as the message, or none |
| `PORTAL_LATER` | Nothing yet: the program ends the call itself, later, with `portal_reply` or `portal_fail` and a copy of `call->ref` |

The answer is written in the core's own buffer for the frame it sends next, so an action does not make the core send, with `portal_leave` or `portal_flush`, while it runs. An answer that does not fit that buffer, or a frame, ends the call `failed`. An answer that would need a number above `PORTAL_MAX_INDEX` ends the connection with `gone`, and the program hears its `PORTAL_CLOSE`. A call that names no action is `unknown`. An action runs once, however often its call arrives: the host takes such a call only while none of its own entries waits to be confirmed. The program is told nothing of a call that an action answers.

`@describe` is answered by the core: `{ "id": "sensor", "description": "a sensor", "actions": { "read": {}, "rename": {} } }`, the names in the order of the list.

`portal_actions` is the set: `{ type, actions, count, check }`. `PORTAL_ACTIONS(list)` makes one from a list. A set that makes up a type, such as `portal_env_actions` of the env library in `../env`, says the type's name: `@describe` then says `"type"` and lists no actions. Its `check`, when it has one, is asked at `portal_expose` whether what is behind `context` can be answered.

A name exposed with `PORTAL_NO_ACTIONS` is answered by the program: each call into it comes as `PORTAL_CALL`, and the program ends it with `portal_reply(core, &ref, value)`, a packed value or `PORTAL_NONE`, or with `portal_fail(core, &ref, code, why)`, an error and its message or `NULL`. So does a call that a host makes into a visit of the program's.

Both answer true when the call has ended, with what was given, or with `failed` when that fits no frame. They answer false when nothing was said: entries of this side wait to be confirmed, and the program says it again after they are, or the connection is over.

## The scope

The core is a scope: `portal_api` is a flat table of named functions, its members, and holds nothing else. Every member but `random` takes its arguments and then the core, and calls every other member through the core's table, never by its name in C. So a member set in the table is the one the core uses everywhere, in its own steps too. The top of `src/portals.c` lists all of them: what the program gives, the packager's two, what the program asks, and the inner steps.

The state of a core, of what it exposes and of a connection is read and written only through `getFromState` and `setInState`. Both are macros, so a program must not define the same two names.

To replace a member, the program copies a table at start and sets that member. The replacement reaches the one it replaced through the table it was copied from:

```c
static portal_api counted;
static bool counting_push(portal_connection *c, portal_event *event, portal_bytes method, uint32_t reply,
                          portal_code code, portal_bytes body, portals_core *core) {
  pushes++;
  return api.push(c, event, method, reply, code, body, core); // the one it replaced
}

counted = api;
counted.push = counting_push;
setInState(&core, api, &counted);
```

A table made like this is in RAM, not in flash. A const table cannot take the change in its own initialiser: C warns when a member is given twice there.

## What the program is told

`portal_next` gives one event at a time:

| Event | What it means |
| --- | --- |
| `PORTAL_CALL` | A call into a name you expose with no actions, or into a visit of yours: run the named action with the payload, then hand the event's `ref` to `portal_reply` or `portal_fail`, now or later |
| `PORTAL_REPLY` | A call of yours ended: with a value, or with an error code |
| `PORTAL_OPEN` | A visitor came in, or your own `portal_enter` was let in |
| `PORTAL_CLOSE` | A connection is over, or your `portal_enter` was turned away |

The name and the payload of an event point into the frame. Read them before you ask for the next event, and keep the frame and the arrival until `portal_next` says there is nothing more.

## Limits

Each is set with `-D` at build time.

| Limit | Default | What it bounds |
| --- | --- | --- |
| `PORTAL_MAX_EXPOSED` | 2 | Names this side can expose at once |
| `PORTAL_MAX_CONNECTIONS` | 4 | Connections at once, hosted and entered together |
| `PORTAL_QUEUE_SIZE` | `PORTAL_FRAME_SIZE` | Bytes of entries not confirmed yet, per connection |
| `PORTAL_FRAME_SIZE` | 256 | The largest frame this side sends |
| `PORTAL_ID_SIZE` | 36 | The longest visitor id this build holds; by default the wire's bound, as an id is 1 to 36 characters, each one byte. A visitor whose id is longer here is answered `failed` |
| `PORTAL_QUIET_TICKS` | 8 | Calls of `portal_tick` without a frame from a visitor, after which its connection is quiet |

A frame below 36 bytes or a queue below 10 does not build.

## Values

A payload or a return value is any CBOR value. The core carries its bytes and never opens it. `PORTAL_NONE` is no bytes at all: no payload, or no message.

The helpers in `src/portals.h` read and write the kinds a simple payload is made of:

| Helper | What it reads or writes |
| --- | --- |
| `portal_read`, `portal_write` | The head of an item: a whole number from 0 up to 32 bits, a length, or how many items a list or a map has |
| `portal_read_bytes`, `portal_write_bytes` | A text or bytes |
| `portal_write_text` | A C string, as a text |
| `portal_read_int`, `portal_write_int` | A whole number below zero too, an `int32_t` |
| `portal_read_bool`, `portal_write_bool` | True or false |
| `portal_write_packed` | A value that is packed already, as it is |

`PORTAL_WRITER(room)` is a writer over a buffer of the program's, and `portal_written(&writer)` is what it wrote, or `PORTAL_NONE` when it did not fit. A reader that meets an item it cannot read fails, and stays failed. A program that needs another kind builds the value itself, or with a CBOR library, and hands the bytes over. The core writes the answer to `@describe` with them.

One value has to fit one frame and the queue. At the default limits that is about 200 bytes.

## Check it

```sh
make test                               # the checks, under the memory checkers, once for each of three sets of limits
make test V=1                           # the same, showing every check and the frames on the wire
make test FRAMES_OUT=/tmp/frames.hex    # and every frame a core sends, appended as one line of hex (about 200 MB)
make size                               # code size and RAM on a Cortex-M33
```

`make size` takes other limits: `make size LIMITS="-DPORTAL_QUEUE_SIZE=512 -DPORTAL_FRAME_SIZE=600"`. It needs a clang that has ARM targets. The one that comes with Xcode has them.

The built files go to `build/`, or to the folder named with `BUILD=`.

## Sizes

Measured with `make size`: a Cortex-M33, optimised for size (`-Os`).

| Exposed | Connections | Queue | Frame | Id | RAM of one core |
| --- | --- | --- | --- | --- | --- |
| 1 | 2 | 128 | 160 | 16 | 580 bytes |
| 2 | 4 | 256 | 256 | 36 | 1,672 bytes (the defaults) |
| 2 | 4 | 512 | 600 | 36 | 3,040 bytes |
| 4 | 16 | 1024 | 1472 | 36 | 19,264 bytes |

The code is 6,936 bytes: 5,402 for the core and 1,534 for the packager (6,454 with `-Oz`). The table is 100 bytes, in flash when it is const. The place of a name the core exposes is 28 bytes. On the stack: an event takes 44 bytes, a piece 64, and an arrival, which holds a piece, 72. The buffer a frame arrives in is the ether's and is not counted.

The library also builds without warnings for Cortex-M0+, Cortex-M4, big-endian ARM, arm64 and x86-64.

## What it does not do

- It comes with one packager, for CBOR. The core reads and writes a frame only through the table's `unpack` and `pack`, so a program that wants its frames in another form, such as JSON, writes those two and sets them in place of `PORTAL_CBOR`. `src/portals.h` says what each does.
- Nothing expires by time. A visitor that vanishes keeps its place until the program ends that connection, or until a new visitor finds every place taken: then a connection that has heard nothing from its visitor for `PORTAL_QUIET_TICKS` calls of `portal_tick` ends with `gone` and gives its place.
- It does not enter again by itself after a connection ends with `gone`.
- The errors the core answers itself, such as `denied`, `unknown` and `failed`, carry their code and mostly no message. The message an action gives with its error does travel.
