# The portals core

The portals core for a small device: it implements the whole paradigm with no heap, no clock and no threads. Every size is fixed at build time. A frame is read in place, where it arrived, and is never copied.

It complies with CEIL Portals, version 1, as defined by [the portals paradigm](https://github.com/ceil-portals/portals-paradigm), and `make test` tests it against the paradigm's test cases, which it reads from `examples.txt` in `../../portals-paradigm` (the paradigm's repository, next to this one) or in the folder you specify with `PARADIGM=`. Its packager writes frames as CBOR. The portals libraries in Rust and Swift run this core, and the TypeScript library writes and reads the same bytes with its packager `cbor`, so a program on any of them can talk to a program on this one, as long as both use the same packager and the same ether.

## Files

| File | Description |
| --- | --- |
| `src/portals.h` | The whole API: the scope, the pieces of a frame, and the functions you call |
| `src/portals.c` | The core. The list at the top of the file names every member of the scope |
| `src/cbor.c` | The packager: frames as CBOR, and the helpers for values. It is the only file that knows the layout |
| `tests/test.c` | The tests |
| `tests/frames.c` | Tests when a frame is sent, and which entries it carries |
| `tests/paradigm.c` | Tests the core against the paradigm's test cases, read from the paradigm's `examples.txt` |
| `tests/fuzz.c` | The fuzz test of the packager and the core, with frames one at a time and in sequences |
| `tests/fuzz.h` | What the fuzz tests of all the libraries share: the inputs, and the loop that passes them to the tested functions |
| `tests/fuzz.mk` | The targets of the fuzz tests, which the Makefile of each library with a fuzz test includes |
| `tests/size/string.h` | A stub for the C library's header, used when `make size` builds for a bare-metal processor |
| `Makefile` | `make test`, `make fuzz` and `make size` |

## Usage

Add `src/portals.c` and `src/cbor.c` to your build and include `src/portals.h`. It needs C99, four functions from the C library (`memcpy`, `memmove`, `memcmp` and `strlen`), and whatever the compiler uses to fill a struct with zeros (`memset`, or on ARM `__aeabi_memclr4` from the compiler's own runtime library).

Define a function table and a core, and set the core's `api` pointer at startup, before you use the core:

```c
static const portal_api api = { .etherSend = radio_send, .etherListen = radio_listen, .etherUnlisten = radio_unlisten,
                                .allow = portal_anyone, .random = arc4random, PORTAL_CBOR, PORTAL_OPERATIONS };
static portals_core core;

core.api = &api; // at startup, before the core is used
```

Set the table at startup, not in the core's initialiser: `static portals_core core = { .api = &api };` would put the whole core, buffers included, in your program's initialised data, which a device also keeps in flash. A core on an ether from `../ether` gets its table from `ether_plug`.

`PORTAL_OPERATIONS` provides the core's own functions, and `PORTAL_CBOR` provides the packager. You provide five:

| Function | Description |
| --- | --- |
| `etherSend(link, frame, length, core)` | Sends a complete frame on a link (see [Sending](#sending)). The frame is the core's own buffer, in which it builds its next frame, so send it or copy it before you return |
| `etherListen(id, link, core)` | From now on, frames addressed to `id` are for this core. `id` is a name the core exposes (with link 0, meaning every link), or one of its own visits (with the link it entered through). It is called before the first frame from that id is sent |
| `etherUnlisten(id, link, core)` | Frames addressed to `id` are no longer for this core, because the name was unexposed or the visit ended |
| `allow(call, core)` | Returns whether this caller may use this action. It is called for every call into what the core exposes, including the call that enters. Without it, nobody is accepted |
| `random()` | Returns 32 unpredictable random bits, for a visitor's id and for the index a host counts from. It is the only function that does not take the core, so the platform's own function, such as `arc4random`, can be used unchanged |

Two are provided ready-made: `portal_anyone` is an `allow` that accepts everyone, for when that is what you want, and `portal_unshared` is a listen and an unlisten that do nothing, for a medium that carries frames for this end only.

An omitted member is NULL, and the core jumps to address 0 when it reaches it. Call `portal_complete(&api)` once at startup: it returns true if every member except `allow` is set. `ether_plug` does this for a core on an ether. Only `allow` may be omitted: then every call into what you expose, starting with `@enter`, is rejected with `denied`, and nobody is accepted.

The header can be included from C++. There, the members of a table must be given in the order of the struct, which is the order above, and that way of writing a table needs C++20.

Every function in the table except `random` takes the core as its last argument. Put your own data in the core's `context` (`core.context = &mine;`), and read it in your functions with `getFromState(core, context)`. No library sets it: an ether from `../ether` keeps its own pointer in the core's `ether`.

A core exposes actions under a name, and enters what other cores expose. A connection joins a visitor and a host, which is the core that exposes what the visitor entered. A link belongs to the medium, and one link can carry many connections.

On a link that carries frames for this end only, the ether passes every frame on. On a medium shared with other ends, such as a bus, it passes on only the frames addressed to an id it was asked to listen for. The core responds with the ended frame to every connection frame of a connection it does not know, so the ether must keep all other frames out.

The core uses version 1 of the frames. A frame of another version ends its connection with `failed`. If the core does not know the connection, it responds with the ended frame and `failed` if the frame is addressed to a name that it exposes, and does not respond in any other case. So a visitor that uses another version is rejected with `failed`, and your `portal_open` into a host that uses another version ends with `PORTAL_CLOSE` and the code `PORTAL_FAILED`.

Each frame that arrives is passed to the core whole, and read one event at a time:

```c
portal_arrival arrival = portal_arrive(link, who, frame, length);
portal_event event;
while (portal_next(&core, &arrival, &event)) handle(&event);
```

`who` is the sender's identity, as reported by the ether: a number, or 0 if the ether identifies nobody. It must be the same for every frame of one sender, because the core remembers one for each connection, and drops every later frame of the connection that has another one. Then, in every iteration of your loop, whether a frame arrived or not:

```c
if (timer_fired()) portal_tick(&core); // once a second, for example
portal_flush(&core);                   // sends one frame for each connection that has something to send
```

Call `portal_tick` from a timer, with a period well above the round-trip time: without it, a call or a reply whose frame was lost is never resent, and a visitor that disappeared never frees its slot. The complete loop is at the top of `src/portals.h`.

A core is not thread-safe: call it from one thread at a time, and never from an interrupt.

When a link ends, `portal_link_ended(&core, link, why, told)` ends every connection that the core holds on it with `gone` and the message `why` (or no message if `why` is `NULL`), and sends nothing for them. `told` is called with the `PORTAL_CLOSE` event of each connection you should be notified about; if `told` is `NULL`, nothing is called. It makes a single pass over the core's connection slots, so it returns even if you enter again on that link from inside `told`. `ether_ended` from `../ether` calls it with your event handler.

## Sending

A frame acknowledges what the core has accepted from the other side, and carries the calls and the replies of this side that are not acknowledged, oldest first, as many as fit. So your `etherSend` does not report what it did with a frame:

- It drops a frame that it cannot send, for example because the link does not exist or the medium refused it. The next frame of the connection carries the same calls and replies, and the core sends one after the next `portal_tick` at the latest.
- It may replace a frame that is not sent yet with the next one of the same connection.

The core sends the ended frame only once. If it does not arrive, the other side gets another one in response to its next connection frame.

The core responds to a frame that arrives if it accepts a call or a reply from it. Otherwise it responds only in four cases: the frame carries calls or replies while none of this side's own waits to be acknowledged, it comes from a visitor that has not received the reply to entering yet, or one of the two cases described in the next two paragraphs applies. Outside those last two cases, a frame that only acknowledges gets no response.

Over some links, you can send only in the response to a frame that arrives, as a server over HTTP. Your `etherSend` then drops each frame for which no request is open. For each frame that arrives from such a link, set `arrival.piece.only_responds = true` before the first `portal_next`. The core then also responds to every frame of a connection while its own calls or replies wait to be acknowledged, because the frame that carried them may have been dropped, or its response lost.

If more calls and replies wait than fit in one frame, the others follow once the other side has acknowledged some of the first. So the frame size, and not the queue size, limits how many of them arrive in one round trip.

## Actions under a name

You expose a set of actions, each a named function, under a name, and the core handles every call into that name: it runs the action that the call names and replies with the action's result.

```c
// Replies with the temperature: { "celsius": 21 }. `rename_sensor` is written the same way.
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

`portal_expose(core, name, description, actions, context)` takes the name, a description (or `NULL`), the actions, and a pointer of your own that each action receives as `context`. The name, the description and the list are kept by pointer, so they must stay valid while the name is exposed. It returns false if the name is not a valid id (1 to 36 characters, each a single byte from `!` to `~`), if the name is already exposed, if no slot is free, if an action has no function, if its name is missing, empty or starts with `@`, or if the set's `check` returns false. Then nothing changes: what you already expose under the name stays as it is, with its visitors.

To replace what you expose under a name, call `portal_unexpose(core, name)`, and then expose the name again. `portal_unexpose` ends every connection under the name: each visitor gets the ended frame with `gone`, and can enter again. You get no `PORTAL_CLOSE` for these connections.

An action reads the call: `call->body` is its payload, and `call->who` is the sender's identity, as reported by the ether. It writes its answer with the value writer, and its return value decides how the call ends:

| Return value | Reply |
| --- | --- |
| `PORTAL_OK` | The value it wrote, or no value if it wrote nothing |
| Another code | That code, with the string it wrote as the message, or no message |
| `PORTAL_LATER` | No reply yet. You end the call yourself later, with `portal_reply` or `portal_fail` and a copy of `call->ref` |

The answer is written into the core's own buffer for the frame it sends next, so an action must not make the core send (with `portal_close` or `portal_flush`) while it runs. An answer that does not fit in that buffer, or in a frame, ends the call with `failed`. An answer that would need an index above `PORTAL_MAX_INDEX` ends the connection with `gone`, and you receive its `PORTAL_CLOSE`. A call that names no action gets `unknown`. An action runs once, however often its call arrives: the host accepts such a call only while none of its own entries is waiting to be acknowledged. You are not notified of a call that an action handles.

An action may call its visitor back with `portal_call`, which returns 0 for a call that would leave no room in the queue for the action's own reply. So the call that runs the action always gets a reply: the answer, or `failed` if the answer does not fit in the room that is left.

The core replies to `@describe` with `{ "id": "sensor", "description": "a sensor", "actions": { "read": {}, "rename": {} } }`. The names are in the order of the list.

`portal_actions` is the set: `{ type, actions, count, check }`. `PORTAL_ACTIONS(list)` makes one from a list. A set that implements a type, such as `portal_space_actions` from the space library in `../space`, sets the type's name: `@describe` then includes `"type"` and lists no actions. If the set has a `check`, `portal_expose` calls it with `context` to ask whether the data behind `context` can be served.

You reply to the calls into a name exposed with `PORTAL_NO_ACTIONS` yourself: each call arrives as a `PORTAL_CALL` event, and you end it with `portal_reply(core, &ref, value)`, where `value` is a packed value or `PORTAL_NONE`, or with `portal_fail(core, &ref, code, why)`, where `code` is an error and `why` its message or `NULL`. The same applies to a call that a host makes into one of your visits.

Both functions return true once the call has ended, with what you passed, or with `failed` if that does not fit in a frame or in the queue. They return false if nothing was queued: either entries of this side are still waiting to be acknowledged, in which case call again once they are, or the connection has ended.

The core replies to `@describe` for every name you expose, with or without actions. A call to `@describe` into one of your visits arrives as a `PORTAL_CALL` event, like any other call into the visit: the host requests a description of what your visit provides. Reply with a description that has no `"id"`, such as `{ "description": "a display", "actions": { "changed": {} } }`, with `{}` under the name of each action that you provide to the host (a visitor that observes a space from `../space` provides `changed`). If what your visit provides implements a type, add `"type"` with the type's name, and leave `actions` empty. Write the description with the helpers in [Values](#values):

```c
static void handle(const portal_event *event) {
  if (event->type == PORTAL_CALL && portal_is(event->method, "@describe")) { // into one of your visits
    uint8_t room[64];
    portal_writer w = PORTAL_WRITER(room); // { "description": "a display", "actions": { "changed": {} } }
    portal_write(&w, PORTAL_MAP, 2);
    portal_write_text(&w, "description");
    portal_write_text(&w, "a display");
    portal_write_text(&w, "actions");
    portal_write(&w, PORTAL_MAP, 1); // the number of actions you provide
    portal_write_text(&w, "changed");
    portal_write(&w, PORTAL_MAP, 0);
    portal_reply(&core, &event->ref, portal_written(&w));
  }
}
```

## The scope

The core is a scope: `portal_api` is a flat table of named functions, called its members, and holds nothing else. Every member except `random` takes its arguments followed by the core, and calls every other member through the core's table, never by its C name. So a member set in the table is the one the core uses everywhere, including in its own steps. The top of `src/portals.c` lists them all: the members you provide, the packager's two, the ones you call, and the internal steps.

The state of a core, of what it exposes and of a connection is read and written only through `getFromState` and `setInState`. Both are macros, so your code must not define the same two names.

To replace a member, copy a table at startup and set that member in the copy. The replacement calls the member it replaced through the table it was copied from:

```c
static portal_api counted;
static bool counting_push(portal_connection *c, portal_event *event, portal_bytes method, uint32_t reply,
                          portal_code code, portal_bytes body, portals_core *core) {
  pushes++;
  return api.push(c, event, method, reply, code, body, core); // the member it replaced
}

counted = api;
counted.push = counting_push;
setInState(&core, api, &counted);
```

A table made like this is in RAM, not in flash. A const table cannot make the change in its own initialiser, because C warns when a member is initialised twice there.

## Events

`portal_next` delivers one event at a time:

| Event | Description |
| --- | --- |
| `PORTAL_CALL` | A call into a name you expose with no actions, or into one of your visits: run the named action with the payload, then pass the event's `ref` to `portal_reply` or `portal_fail`, immediately or later |
| `PORTAL_REPLY` | One of your calls ended, with a value or with an error code. The event carries the index that the other side sent, in `ref.index`: you must ignore a reply to a call that you did not make, or that already has its reply |
| `PORTAL_OPEN` | A visitor entered, or your own `portal_open` was accepted |
| `PORTAL_CLOSE` | A connection ended, or your `portal_open` was rejected |

The name and the payload of an event point into the frame. Read them before you ask for the next event, and keep the frame and the arrival until `portal_next` returns false.

## Limits

Set each one with `-D` at build time.

| Limit | Default | Description |
| --- | --- | --- |
| `PORTAL_MAX_EXPOSED` | 2 | Names this side can expose at the same time |
| `PORTAL_MAX_CONNECTIONS` | 4 | Connections at the same time, hosted and entered combined |
| `PORTAL_QUEUE_SIZE` | `PORTAL_FRAME_SIZE` | Bytes of unacknowledged entries, per connection |
| `PORTAL_FRAME_SIZE` | 256 | The largest frame this side sends |
| `PORTAL_ID_SIZE` | 36 | The longest visitor id this build can store; by default the longest id the frames allow, since an id is 1 to 36 characters of one byte each. A visitor whose id is longer than this is rejected with `failed` |
| `PORTAL_QUIET_TICKS` | 8 | Calls of `portal_tick` without a frame from a visitor, after which its connection is quiet |

Setting the frame size below 36 bytes or the queue size below 14 bytes is a compile error.

A frame also carries the ids of both sides. With a frame size of 97 bytes or more, a reply with no value fits in a frame whatever the two ids are. With a smaller one, it may not fit, and then the connection ends with `failed`: the visitor cannot enter, or its connection ends later, when its indexes take more bytes. The ended frame between two ids of 36 characters takes 79 bytes, and an ended frame that does not fit is not sent.

## Values

A payload or a return value is any CBOR value. The core carries its bytes and never looks inside it. `PORTAL_NONE` means no bytes at all: no payload, or no message.

The helpers in `src/portals.h` read and write the kinds of items that a simple payload is made of:

| Helper | Reads or writes |
| --- | --- |
| `portal_read`, `portal_write` | The head of an item: an unsigned integer of up to 32 bits, a length, or the number of items in a list or a map |
| `portal_read_bytes`, `portal_write_bytes` | A text string or a byte string |
| `portal_write_text` | A C string, as a text string |
| `portal_read_int`, `portal_write_int` | A signed integer, as an `int32_t` |
| `portal_read_bool`, `portal_write_bool` | True or false |
| `portal_write_packed` | An already packed value, unchanged |

`PORTAL_WRITER(room)` is a writer over a buffer of yours, and `portal_written(&writer)` returns what it wrote, or `PORTAL_NONE` if it did not fit. A reader that meets an item it cannot read fails, and stays failed. If you need another kind of item, build the value yourself, or with a CBOR library, and pass the bytes. The core writes its reply to `@describe` with these helpers.

A value must fit in one frame and in the queue. At the default limits, that is about 200 bytes.

## Testing

```sh
make test                               # runs the tests under the sanitizers, once for each of three sets of limits
make test V=1                           # the same, showing every test and the frames on the wire
make test FRAMES_OUT=/tmp/frames.hex    # also appends every frame a core sends to the file, one line of hex each (about 200 MB)
make test INPUTS=1000000                # the same, with more inputs for the fuzz test (default: 10000)
make fuzz                               # runs the checks of the fuzz test with libFuzzer
make size                               # code size and RAM on a Cortex-M33
```

The last part of `make test` is a fuzz test. It passes the paradigm's test cases, and mutated copies of them, to the packager and to a core, one at a time and in sequences, and checks for each frame that the core follows the paradigm's rules. The mutated copies are the same in every run. `make fuzz` runs three programs, each for 30 seconds, or for the time you specify with `FUZZ_SECONDS=`. It needs a clang with the libFuzzer runtime, which the one that comes with Xcode does not have.

`make size` accepts other limits: `make size LIMITS="-DPORTAL_QUEUE_SIZE=512 -DPORTAL_FRAME_SIZE=600"`. It needs a clang with ARM targets. The one that comes with Xcode has them.

Build output goes to `build/`, or to the folder you specify with `BUILD=`.

## Sizes

Measured with `make size` for a Cortex-M33, optimised for size (`-Os`).

| Exposed | Connections | Queue | Frame | Id | RAM per core |
| --- | --- | --- | --- | --- | --- |
| 1 | 2 | 128 | 160 | 16 | 580 bytes |
| 2 | 4 | 256 | 256 | 36 | 1,672 bytes (the defaults) |
| 2 | 4 | 512 | 600 | 36 | 3,040 bytes |
| 4 | 16 | 1024 | 1472 | 36 | 19,264 bytes |

The code is 7,361 bytes: 5,847 for the core and 1,514 for the packager (6,765 with `-Oz`). The table is 100 bytes, in flash if it is const. The slot for a name the core exposes is 28 bytes. On the stack, an event takes 44 bytes, a piece 64, and an arrival, which holds a piece, 72. The buffer a frame arrives in belongs to the ether and is not counted.

The library also builds without warnings for Cortex-M0+, Cortex-M4, big-endian ARM, arm64 and x86-64.

## Limitations

- It comes with one packager for the core's table, the CBOR packager. The core reads and writes a frame only through the table's `unpack` and `pack`, so if you want the core itself to read and write another format, write those two functions and set them in place of `PORTAL_CBOR`. `src/portals.h` describes what each one does. The JSON packager in `../packager-json` is used by an ether, and replaces nothing in the table.
- Nothing expires on a timer. A visitor that disappears keeps its slot until you end that connection, or until a new visitor finds no free slot. Then a connection that has received nothing from its visitor for `PORTAL_QUIET_TICKS` calls of `portal_tick` ends with `gone` and gives up its slot.
- It does not enter again automatically after a connection ends with `gone`.
- The errors that the core sends itself, such as `denied`, `unknown` and `failed`, carry their code, and most carry no message. The message that an action writes with its error is sent.
