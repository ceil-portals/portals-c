// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Portals in C: the portals core.
//
// It is made for a small device:
// all of the protocol, with no heap, no clock and no threads. Every size is fixed at build time. A
// frame is read in place, where the medium put it, and is never turned into a tree of values.
//
// A core exposes actions under a name, and enters what other cores expose. Of a connection, the side
// that exposes is the host, and the side that entered is the visitor.
//
// THE SCOPE
//
// The core is a scope: a table of named functions, `portal_api`, which holds nothing else. Each
// member but `random` takes its arguments and then the core, and reaches every other member through
// the core's table. The top of portals.c lists them all. A table holds functions only, so a program's
// table can be const, in flash, shared by every core.
//
// HOW IT IS DRIVEN
//
//   static const portal_api api = { .etherSend = radio_send,         // how a frame leaves
//                                   .etherListen = radio_listen,     // frames to this id are for me from now on
//                                   .etherUnlisten = radio_unlisten, // and no longer
//                                   .allow = allow,                  // may this caller use this action
//                                   .random = random32,              // for my ids, and the index a host counts from
//                                   PORTAL_CBOR,                     // the packager
//                                   PORTAL_OPERATIONS };             // the library's members
//   static const portal_action actions[] = { { "read", read_celsius } }; // the actions, by name
//   static portals_core core;                                        // all zero, in RAM only
//
//   core.api = &api;                                                 // first: an initialiser would keep the whole core in flash
//   portal_expose(&core, "sensor", "a sensor", PORTAL_ACTIONS(actions), NULL); // the core runs its actions
//
//   for (;;) {
//     if (radio_read(frame, &length, &link)) {                       // the ether: a whole frame arrived
//       portal_arrival arrival = portal_arrive(link, 0, frame, length);
//       portal_event event;
//       while (portal_next(&core, &arrival, &event)) handle(&event); // one thing at a time
//     }
//     portal_flush(&core);                                           // one frame per connection with something to say
//   }
//
// THE FRAMES
//
// `unpack` reads a frame that arrived as pieces: its head first, then one entry at a time. Bytes that
// are not a frame give no piece, a head whose `from` or `to` is not an id among them.
// `receive` takes one piece. `pack` adds one piece to a frame that leaves. The packager in cbor.c
// writes the frames as CBOR and states that layout. Nothing else in the core knows it, so another
// packager can take its place with no change to the core.
//
// HOW IT BEHAVES
//
//   - Events are asked for one at a time, and each ask reads one more piece of the frame. There is
//     no list of events.
//   - The core keeps no table of calls that wait. A reply event carries the index of the call.
//     When a connection ends, the program gets one PORTAL_CLOSE, not a reply for each call that waited.
//   - What the program ends itself is not reported back to it: leaving, unexposing, and a call or a
//     reply of the program's that would need a number above PORTAL_MAX_INDEX. portal_call returns 0,
//     and portal_reply and portal_fail false, for that one.
//   - Ended frames leave at once through `etherSend`. Connection frames leave at portal_flush, one
//     per connection.
//   - A frame carries as many unconfirmed entries as fit PORTAL_FRAME_SIZE, oldest first.
//   - Nobody gets in unless `allow` says so: every call into what is exposed, `@enter` first, is asked
//     of it, and a table with no `allow` has every such call answered with denied.
//   - What is exposed with actions answers a call itself, with the action the call names: the core runs
//     it and replies with what it gives, and the program is told nothing of that call. A call that names
//     no action is unknown. What is exposed with no actions hands every call to the program.
//   - A call the core answers itself is not taken while its queue has no room for the answer.
//     It comes again, like any entry that was not confirmed. An answer that can never fit is failed.
//     A host takes a call for an action or for the program only while none of its own entries waits to
//     be confirmed, so the action's answer, or one the program gives at once, finds the queue empty, and
//     an action runs once. Until then that call comes again too. A visitor takes a call of the host
//     as it comes: if both sides waited for the other, two calls that cross would wait for ever. A
//     host does not call a reserved name on its visitor: portal_call returns 0 for it, as the
//     visitor's answer, unknown, could wait behind the visitor's own calls for ever.
//   - The core has no clock: portal_tick is the only time it knows. A host counts the calls of
//     portal_tick since each visitor's last frame, and at PORTAL_QUIET_TICKS of them the connection is
//     quiet. Being quiet does not end it, and what is not confirmed is still said again.
//   - When every place is taken, a new visitor gets the place of a hosted connection that has not
//     opened yet. When there is none, a quiet connection gives its place: it ends with gone, its
//     visitor gets the ended frame and the program PORTAL_CLOSE. When there is neither, the new visitor
//     is answered with the ended frame and failed, and so is a visitor whose id is longer than
//     PORTAL_ID_SIZE.
//   - Who the medium vouches for is a number, `who`, and a host compares it as a number.
//   - A frame reaches the core only on a link of its own or addressed to an id it listens for: on
//     a medium shared with other ends, the ether lets through nothing else. So every frame
//     of a connection the core does not know is answered with the ended frame and gone, unless
//     it is a beginning.
//   - A message that is not text makes a reply unreadable, and an unreadable reply ends the
//     connection with failed. An unreadable message in the ended frame is left out.
//
// IN MEMORY
//
//   - A connection, and what is exposed, are each known by a pointer to their place. No place is NULL.
//   - Ids, names and messages are bytes, as they are in the frame: `portal_bytes`, or a C string
//     where the program gives one. A body is a packed value, in bytes.
//   - An id is 1 to 36 characters, each one byte: portal_is_id says which. So it is held in 36 bytes.
//   - The queue is bytes: each entry as it was packed, with its length in two bytes in front of it.
//   - The frame handed to `etherSend` is the core's own buffer, where its next frame is built:
//     the ether sends it or copies it before it returns.
//
// LEFT OUT
//
//   - The other side's frame limit. This side limits what it sends, not what it is sent.
//   - Most error messages. The code travels, the text mostly does not.
//   - Entering again by itself after a "gone".

#ifndef PORTALS_H
#define PORTALS_H
#define PORTALS_VERSION "0.1.0"
#define PORTALS_FRAMES 1 // the version of the frames, as the paradigm numbers them

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

// ───────────────────────────────── the limits ────────────────────────────────
// Override any of them with -D.

#ifndef PORTAL_MAX_EXPOSED
#define PORTAL_MAX_EXPOSED 2 // names this side can expose at once
#endif
#ifndef PORTAL_MAX_CONNECTIONS
#define PORTAL_MAX_CONNECTIONS 4 // connections at once, hosted and entered together
#endif
#ifndef PORTAL_QUEUE_SIZE
#define PORTAL_QUEUE_SIZE PORTAL_FRAME_SIZE // bytes of entries not confirmed yet, per connection
#endif
#ifndef PORTAL_FRAME_SIZE
#define PORTAL_FRAME_SIZE 256 // the largest frame this side sends
#endif
#ifndef PORTAL_ID_SIZE
#define PORTAL_ID_SIZE 36 // the longest visitor id this build holds: by default the wire's bound
#endif
#ifndef PORTAL_QUIET_TICKS
#define PORTAL_QUIET_TICKS 8 // calls of portal_tick without a frame from a visitor, after which its connection is quiet
#endif
#ifndef PORTAL_MAX_INDEX
#define PORTAL_MAX_INDEX 4294967295u // the largest index
#endif

// ───────────────────────────────── bytes ─────────────────────────────────────

// A piece of text or of bytes that lives somewhere else. `at` is NULL when there is none.
typedef struct {
  const uint8_t *at;
  size_t length;
} portal_bytes;

// None: no payload, no message.
#define PORTAL_NONE ((portal_bytes){ NULL, 0 })

// Reads forward through bytes. After anything it cannot read, `at` is NULL and stays NULL.
typedef struct {
  const uint8_t *at, *end;
} portal_reader;

// Writes forward into bytes. It did not fit when `length` has passed `capacity`. A writer with no
// room writes nothing and only counts.
typedef struct {
  uint8_t *bytes;
  size_t capacity, length;
} portal_writer;

static inline portal_bytes portal_bytes_of(const char *text);
static inline bool portal_is(portal_bytes text, const char *word);
static inline portal_reader portal_reader_of(portal_bytes bytes);
// An id: 1 to 36 visible ASCII characters, each one byte from ! to ~. The `from` and `to` of a frame are ids, and
// so is every name a program exposes or enters.
static inline bool portal_is_id(portal_bytes text);

// ───────────────────────────────── values ────────────────────────────────────
// The few pieces of CBOR the frames are made of, from the packager in cbor.c. They are public so
// that an action can read and write simple payloads with them.

enum { PORTAL_UINT = 0, PORTAL_NEGATIVE = 1, PORTAL_BYTES = 2, PORTAL_TEXT = 3, PORTAL_LIST = 4, PORTAL_MAP = 5, PORTAL_SIMPLE = 7 };
enum { PORTAL_FALSE = 20, PORTAL_TRUE = 21 }; // the two simple values a boolean is

// The number at the head of the next item: a whole number itself, the length of a text or of
// bytes, how many items a list has, how many pairs a map has.
uint32_t portal_read(portal_reader *reader, uint8_t type);
// The next item, a text or a byte string.
portal_bytes portal_read_bytes(portal_reader *reader, uint8_t type);
void portal_write(portal_writer *writer, uint8_t type, uint32_t number);
void portal_write_bytes(portal_writer *writer, uint8_t type, portal_bytes bytes);

// A writer over a buffer of the program's: portal_writer w = PORTAL_WRITER(room);
#define PORTAL_WRITER(buffer) ((portal_writer){ (buffer), sizeof(buffer), 0 })
// What a writer wrote, or PORTAL_NONE when it did not fit.
portal_bytes portal_written(const portal_writer *writer);

static inline void portal_write_text(portal_writer *writer, const char *text); // a C string, as a text
static inline void portal_write_int(portal_writer *writer, int32_t number);    // a whole number, below zero too
static inline void portal_write_bool(portal_writer *writer, bool value);
void portal_write_packed(portal_writer *writer, portal_bytes value);           // a value that is packed already, as it is
// The next item as a whole number, below zero too. One that is no whole number, or does not fit, fails the reader.
int32_t portal_read_int(portal_reader *reader);
// The next item as true or false: the one byte f4 or f5. Anything else fails the reader.
bool portal_read_bool(portal_reader *reader);

// ───────────────────────────────── what happens ──────────────────────────────

// How a call ends, and why a connection is over. `gone` and `timeout` mean the result is unknown.
// PORTAL_LATER never travels: an action returns it when the program ends the call itself. It is far from
// the six codes, and a code read from a frame is never it.
typedef enum { PORTAL_OK, PORTAL_DENIED, PORTAL_UNKNOWN, PORTAL_FAILED, PORTAL_GONE, PORTAL_TIMEOUT, PORTAL_LATER = 255 } portal_code;

// Which call. It holds nothing that points into a frame, so it may be kept for a later reply.
typedef struct {
  uint32_t connection; // what portal_enter returned, or what PORTAL_OPEN named
  uint32_t index;      // the call's index in that connection
  portal_bytes name;   // the name of what it is about: one I expose, or the one I entered
} portal_ref;

typedef enum {
  PORTAL_CALL = 1, // into a name I expose with no actions, or into my visit: run `method` with the payload in `body`, then hand `ref` to portal_reply or portal_fail
  PORTAL_REPLY,    // a call of mine ended: `ref.index` is what portal_call returned
  PORTAL_OPEN,     // a visitor confirmed my reply to its `@enter`, or my portal_enter was let in
  PORTAL_CLOSE,    // a connection that opened is over, or my portal_enter ended before it opened
} portal_event_type;

// One thing that happened. `method` and `body` point into the frame: read them before the next one.
typedef struct {
  portal_event_type type; // 0: nothing happened
  portal_ref ref;
  uint32_t who;        // who the medium vouches for
  portal_bytes method; // CALL
  portal_code code;    // REPLY, CLOSE
  portal_bytes body;   // CALL, and REPLY with code 0: a payload. Otherwise a message
} portal_event;

// ───────────────────────────────── actions ───────────────────────────────────

// An action. It reads the call (`call->body` is its payload, `call->who` who the medium vouches for)
// and writes its answer. What it returns is how the call ends:
//   PORTAL_OK      with one packed value written, or nothing written for no value;
//   another code   with nothing written, or one text written, which is the message;
//   PORTAL_LATER   the program ends the call itself, later, with portal_reply or portal_fail and a copy of `call->ref`.
// `context` is the pointer its actions were exposed with. While it runs it does not make the core send.
typedef portal_code (*portal_run)(const portal_event *call, portal_writer *answer, const void *context);

typedef struct {
  const char *name;
  portal_run run;
} portal_action;

// The actions exposed under a name. A set that makes up a type says the type's name: `@describe` then answers
// with that type and lists no actions. `check`, when it is set, is asked at portal_expose whether what is behind
// `context` can be answered.
typedef struct {
  const char *type;
  const portal_action *actions;
  size_t count;
  bool (*check)(const void *context);
} portal_actions;

// Actions of the program's own, from its list.
#define PORTAL_ACTIONS(list) ((portal_actions){ NULL, (list), sizeof(list) / sizeof *(list), NULL })
// No actions: every call into what is exposed goes to the program as PORTAL_CALL, and the program replies.
#define PORTAL_NO_ACTIONS ((portal_actions){ NULL, NULL, 0, NULL })

// ───────────────────────────────── what a program calls ──────────────────────
// Each calls its member through the core's table.
//
// The method portal_call is given is copied at the call. Only the name given to portal_expose or portal_enter,
// and the description and actions given to portal_expose, are kept by pointer: they have to stay where they are
// while they are in use.
// One caller at a time: nothing here is safe to call from two threads, or from an interrupt.

typedef struct portal_api portal_api;
typedef struct portals_core portals_core;

// True when every member of a table but `allow` is set. A member left out is NULL: the program builds and runs,
// and the core jumps to address 0 when it reaches that member. `allow` alone may be left out, and then nobody
// gets in. Call it once at start.
static inline bool portal_complete(const portal_api *api);

// Exposes actions under a name, for visitors to enter: the name, what it is in words (or NULL), the actions, and a
// pointer of the program's own that each action is handed. The name, the description and the actions are kept by
// pointer: they stay where they are while the name is exposed. False: the name is not an id, every place is taken,
// an action has no name or no function, or the set's `check` answered false.
static inline bool portal_expose(portals_core *core, const char *name, const char *description, portal_actions actions,
                                 const void *context);
// Takes it back. Its visitors get the ended frame.
static inline void portal_unexpose(portals_core *core, const char *name);
// Begins a connection with what another core exposes under `name`: makes my id and queues the call `@enter`. The
// connection is usable at once: calls made before it opens wait behind `@enter`. PORTAL_OPEN or
// PORTAL_CLOSE follows. 0: no free place, or the name is not an id or fits no frame.
static inline uint32_t portal_enter(portals_core *core, const char *name, uint32_t link);
// Queues a call. Returns its index, which the PORTAL_REPLY will carry. 0: it could not be queued, the
// connection is over, or a host named a reserved name for its visitor.
static inline uint32_t portal_call(portals_core *core, uint32_t connection, const char *method, portal_bytes payload);
// Ends a call with a value: a packed value, or PORTAL_NONE for nothing. The call is one that came as PORTAL_CALL,
// or one that an action left for later with PORTAL_LATER: `ref` is the event's, or a copy of it. True: the call
// has ended, with what was given, or with failed when that fits no frame. False: nothing was said: entries of
// this side wait to be confirmed, and the program says it again after they are, or the connection is over.
static inline bool portal_reply(portals_core *core, const portal_ref *ref, portal_bytes value);
// Ends it with an error: one of the five codes that are not PORTAL_OK, and why in words, or NULL for no message.
// Any other code ends it failed. True and false mean what they mean for portal_reply.
static inline bool portal_fail(portals_core *core, const portal_ref *ref, portal_code code, const char *why);
// Ends a connection from this side: the ended frame with gone. Before PORTAL_OPEN it gives up.
static inline void portal_leave(portals_core *core, uint32_t connection);
// Sends one frame for each connection that has something to say. Call it once per turn.
static inline void portal_flush(portals_core *core);
// Marks everything not confirmed to be said again at the next flush, a waiting `@enter` included.
// It is also the core's only clock: a host counts its calls since each visitor's last frame, and at
// PORTAL_QUIET_TICKS of them that connection is quiet: it gives its place to a new visitor when every place
// is taken. Call it from a timer, well above the round trip, on a medium that repeats by itself too.
static inline void portal_tick(portals_core *core);

// Two of the program's members, ready: an `allow` that lets everyone in, for a program that means to, and a listen
// and unlisten that do nothing, for a medium that carries frames for this end alone.
bool portal_anyone(const portal_event *call, portals_core *core);
void portal_unshared(portal_bytes id, uint32_t link, portals_core *core);

// The rest of this file is for someone who writes an ether or a packager, or replaces a member of the table.

// ───────────────────────────────── the state ─────────────────────────────────
// A field of a core, of what is exposed and of a connection is read and written only through
// these two. They are bound at build time and cost nothing.

#define getFromState(of, field) ((of)->field)
#define setInState(of, field, value) ((of)->field = (value))

// ───────────────────────────────── pieces ────────────────────────────────────
// A frame, a part at a time: what `unpack` reads and `pack` writes. What a piece names points into
// the frame it was read from, or at what is to be packed.

typedef enum {
  PORTAL_PIECE_HEAD = 1, // a connection frame up to its entries: from, to, sync, and how many entries `count`
  PORTAL_PIECE_ENDED,    // the connection is over: from, to, code, and a message in `body`
  PORTAL_PIECE_CALL,     // an entry that calls: index, name, and a payload in `body`
  PORTAL_PIECE_REPLY,    // an entry that replies: index, reply, code, and in `body` a payload for code 0, a message otherwise
  PORTAL_PIECE_PACKED,   // packed only: an entry of mine packed already, in `body`, after `count` others of its frame
  PORTAL_PIECE_FOOT,     // packed only: what ends a connection frame
} portal_piece_kind;

typedef struct {
  uint8_t kind;           // portal_piece_kind. 0: nothing read yet
  bool whole;             // unpacked: every part it names could be read. What that means is the core's to decide
  uint32_t link, who;     // where the frame came from, and who the medium vouches for
  uint32_t sync, count;   // the frame's: an entry carries its frame's sync
  uint32_t index, reply, code; // an entry's numbers. A code is as it was read
  portal_bytes from, to;  // the frame's ids: an entry carries them too
  portal_bytes name, body;
} portal_piece;

// ───────────────────────────────── the core ──────────────────────────────────

typedef struct {
  uint32_t handle;        // 0: this place is free. The program's name for the connection
  uint16_t quiet;         // a host's count of portal_tick since the visitor's last frame, up to PORTAL_QUIET_TICKS
  portal_bytes name;      // the name of the side that exposes: mine when hosted, theirs when I entered
  uint32_t link, who;     // the sender: where their latest frame came from, who the medium vouches for
  uint32_t first;         // the index I started counting from: random when hosted, 1 for a visitor
  uint32_t next, sync;    // my next index, and how far I have taken theirs
  uint16_t count, length; // my entries not confirmed yet: how many, and their bytes in `queue`
  bool hosted, opened, dirty;
  uint8_t id_length;
  char id[PORTAL_ID_SIZE]; // the visitor's id, made by the visitor
  uint8_t queue[PORTAL_QUEUE_SIZE];
} portal_connection;

typedef struct {
  const char *name;
  const char *description; // what it is, in words, or NULL
  portal_actions actions;
  const void *context; // the program's, handed to each action
} portal_exposed;

// The scope. Every member but `random` takes the core last. portals.c says what each does.
struct portal_api {
  // Given by the program.
  // The frame is the core's own buffer, where its next frame is built: send it or copy it before returning.
  void (*etherSend)(uint32_t link, const uint8_t *frame, size_t length, portals_core *core);
  void (*etherListen)(portal_bytes id, uint32_t link, portals_core *core);   // link 0: every link
  void (*etherUnlisten)(portal_bytes id, uint32_t link, portals_core *core);
  bool (*allow)(const portal_event *call, portals_core *core); // asked for every call into what is exposed, `@enter` first. NULL: nobody gets in
  // 32 bits nobody can guess. The one member that does not take the core: the bits are the platform's, so its own
  // function, such as arc4random, fits as it is.
  uint32_t (*random)(void);

  // The packager.
  bool (*unpack)(portal_reader *from, portal_piece *piece, portals_core *core);     // the next piece. False: nothing more, or not a frame
  bool (*pack)(portal_writer *into, const portal_piece *piece, portals_core *core); // adds one piece. False: it does not fit

  // Asked from outside.
  bool (*expose)(const char *name, const char *description, portal_actions actions, const void *context, portals_core *core);
  void (*unexpose)(const char *name, portals_core *core);
  bool (*receive)(const portal_piece *piece, portal_event *event, portals_core *core);
  uint32_t (*enter)(const char *name, uint32_t link, portals_core *core);
  uint32_t (*call)(uint32_t connection, const char *method, portal_bytes payload, portals_core *core);
  bool (*reply)(const portal_ref *ref, portal_code code, portal_bytes body, portals_core *core);
  void (*leave)(uint32_t connection, portals_core *core);
  void (*flush)(portals_core *core);
  void (*repeat)(portals_core *core);

  // Inner steps.
  portal_connection *(*begin)(portal_bytes name, bool hosted, uint32_t link, uint32_t who, portals_core *core);
  void (*end)(portal_connection *c, portal_event *event, portal_code code, portal_bytes message, bool answer, portals_core *core);
  bool (*push)(portal_connection *c, portal_event *event, portal_bytes method, uint32_t reply, portal_code code, portal_bytes body,
               portals_core *core);
  bool (*decide)(const portal_connection *c, portal_event *call, portals_core *core);
  bool (*start)(portal_connection *c, const portal_piece *head, portal_event *event, portals_core *core);
  bool (*take)(portal_connection *c, const portal_piece *entry, portal_event *event, portals_core *core);
  bool (*confirm)(portal_connection *c, uint32_t sync, portals_core *core);
  void (*say)(portal_connection *c, portals_core *core);
  void (*over)(uint32_t link, portal_bytes from, portal_bytes to, portal_code code, portal_bytes message, portals_core *core);
};

struct portals_core {
  const portal_api *api; // the scope. Set by the program before use
  void *context;         // the program's own, for its own members: no library sets it
  void *ether;           // an ether's own, for the table's ether members: ether_plug of ether.h sets it

  // The core's own. All zero to start with.
  portal_exposed exposed[PORTAL_MAX_EXPOSED];
  portal_connection connections[PORTAL_MAX_CONNECTIONS];
  uint32_t serial;
  uint8_t out[PORTAL_FRAME_SIZE];
};

// A frame that arrived, while it is read: what is left of it, and the piece read last. An entry is
// read over the head, so it carries the head's ids and sync. The program keeps it while it handles the
// frame.
typedef struct {
  portal_reader frame;
  portal_piece piece;
} portal_arrival;

// ───────────────────────────────── what an ether calls ───────────────────────

// A whole frame arrived. It is read by portal_next, and has to stay where it is until then.
portal_arrival portal_arrive(uint32_t link, uint32_t who, const uint8_t *frame, size_t length);
// What the frame comes to, one thing at a time. False when it has nothing more.
bool portal_next(portals_core *core, portal_arrival *arrival, portal_event *event);
// A link is over: every connection the core holds on it ends with `gone` and the message `why` (NULL: none),
// and nothing is sent for it. `told` is called with the PORTAL_CLOSE of each one the program is to hear of
// (NULL: nobody is told). It is one pass over the core's places, so it ends even when the program enters
// again on that link while it is told.
void portal_link_ended(portals_core *core, uint32_t link, const char *why, void (*told)(const portal_event *event, portals_core *core));

// ───────────────────────────────── the defaults ──────────────────────────────
// The library's own members, and the binary packager's. A table starts from these.

bool portal_op_expose(const char *name, const char *description, portal_actions actions, const void *context, portals_core *core);
void portal_op_unexpose(const char *name, portals_core *core);
bool portal_op_receive(const portal_piece *piece, portal_event *event, portals_core *core);
uint32_t portal_op_enter(const char *name, uint32_t link, portals_core *core);
uint32_t portal_op_call(uint32_t connection, const char *method, portal_bytes payload, portals_core *core);
bool portal_op_reply(const portal_ref *ref, portal_code code, portal_bytes body, portals_core *core);
void portal_op_leave(uint32_t connection, portals_core *core);
void portal_op_flush(portals_core *core);
void portal_op_repeat(portals_core *core);
portal_connection *portal_op_begin(portal_bytes name, bool hosted, uint32_t link, uint32_t who, portals_core *core);
void portal_op_end(portal_connection *c, portal_event *event, portal_code code, portal_bytes message, bool answer, portals_core *core);
bool portal_op_push(portal_connection *c, portal_event *event, portal_bytes method, uint32_t reply, portal_code code, portal_bytes body,
                    portals_core *core);
bool portal_op_decide(const portal_connection *c, portal_event *call, portals_core *core);
bool portal_op_start(portal_connection *c, const portal_piece *head, portal_event *event, portals_core *core);
bool portal_op_take(portal_connection *c, const portal_piece *entry, portal_event *event, portals_core *core);
bool portal_op_confirm(portal_connection *c, uint32_t sync, portals_core *core);
void portal_op_say(portal_connection *c, portals_core *core);
void portal_op_over(uint32_t link, portal_bytes from, portal_bytes to, portal_code code, portal_bytes message, portals_core *core);

bool portal_cbor_unpack(portal_reader *from, portal_piece *piece, portals_core *core);
bool portal_cbor_pack(portal_writer *into, const portal_piece *piece, portals_core *core);

#define PORTAL_OPERATIONS                                                                                                        \
  .expose = portal_op_expose, .unexpose = portal_op_unexpose, .receive = portal_op_receive, .enter = portal_op_enter,            \
  .call = portal_op_call, .reply = portal_op_reply, .leave = portal_op_leave, .flush = portal_op_flush,                          \
  .repeat = portal_op_repeat, .begin = portal_op_begin, .end = portal_op_end, .push = portal_op_push, .decide = portal_op_decide, \
  .start = portal_op_start, .take = portal_op_take, .confirm = portal_op_confirm, .say = portal_op_say, .over = portal_op_over

#define PORTAL_CBOR .unpack = portal_cbor_unpack, .pack = portal_cbor_pack

// ───────────────────────────────── the bodies of the calls ───────────────────

static inline portal_bytes portal_bytes_of(const char *text) {
  portal_bytes bytes = { (const uint8_t *)text, strlen(text) };
  return bytes;
}
static inline bool portal_is(portal_bytes text, const char *word) {
  return text.at && text.length == strlen(word) && memcmp(text.at, word, text.length) == 0;
}
static inline portal_reader portal_reader_of(portal_bytes bytes) {
  portal_reader reader = { bytes.at, bytes.at ? bytes.at + bytes.length : NULL };
  return reader;
}
static inline bool portal_is_id(portal_bytes text) {
  if (text.length - 1u >= 36) return false;
  for (size_t i = 0; i < text.length; i++)
    if ((uint8_t)(text.at[i] - '!') > '~' - '!') return false; // below ! or above ~
  return true;
}

static inline void portal_write_text(portal_writer *writer, const char *text) {
  portal_write_bytes(writer, PORTAL_TEXT, portal_bytes_of(text));
}
static inline void portal_write_int(portal_writer *writer, int32_t number) {
  portal_write(writer, (uint8_t)(number < 0 ? PORTAL_NEGATIVE : PORTAL_UINT), (uint32_t)(number < 0 ? -1 - number : number));
}
static inline void portal_write_bool(portal_writer *writer, bool value) {
  portal_write(writer, PORTAL_SIMPLE, value ? PORTAL_TRUE : PORTAL_FALSE);
}

static inline bool portal_complete(const portal_api *api) {
  static const uint8_t unset[sizeof(void (*)(void))] = { 0 };
  for (size_t at = 0; at < sizeof *api; at += sizeof unset)
    if (at != offsetof(portal_api, allow) && !memcmp((const uint8_t *)api + at, unset, sizeof unset)) return false;
  return true;
}
static inline bool portal_expose(portals_core *core, const char *name, const char *description, portal_actions actions,
                                 const void *context) {
  return core->api->expose(name, description, actions, context, core);
}
static inline void portal_unexpose(portals_core *core, const char *name) {
  core->api->unexpose(name, core);
}
static inline uint32_t portal_enter(portals_core *core, const char *name, uint32_t link) {
  return core->api->enter(name, link, core);
}
static inline uint32_t portal_call(portals_core *core, uint32_t connection, const char *method, portal_bytes payload) {
  return core->api->call(connection, method, payload, core);
}
static inline bool portal_reply(portals_core *core, const portal_ref *ref, portal_bytes value) {
  return core->api->reply(ref, PORTAL_OK, value, core);
}
static inline bool portal_fail(portals_core *core, const portal_ref *ref, portal_code code, const char *why) {
  portal_bytes message = { (const uint8_t *)why, why ? strlen(why) : 0 };
  return core->api->reply(ref, code >= PORTAL_DENIED && code <= PORTAL_TIMEOUT ? code : PORTAL_FAILED, message, core);
}
static inline void portal_leave(portals_core *core, uint32_t connection) {
  core->api->leave(connection, core);
}
static inline void portal_flush(portals_core *core) {
  core->api->flush(core);
}
static inline void portal_tick(portals_core *core) {
  core->api->repeat(core);
}

#ifdef __cplusplus
}
#endif

#endif
