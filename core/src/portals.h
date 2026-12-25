// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Portals in C: the portals core.
//
// It is designed for a small device: it implements the whole paradigm with no heap, no clock and no
// threads. Every size is fixed at build time. A frame is read in place, where the medium put it, and
// is never turned into a tree of values.
//
// A core exposes actions under a name, and enters what other cores expose. In a connection, the side
// that exposes is the host, and the side that entered is the visitor.
//
// THE SCOPE
//
// The core is a scope: a table of named functions, `portal_api`, which holds nothing else. Each
// member except `random` takes its arguments followed by the core, and calls every other member
// through the core's table. The top of portals.c lists them all. A table holds only functions, so an
// application's table can be const, in flash, and shared by every core.
//
// HOW IT IS DRIVEN
//
//   static const portal_api api = { .etherSend = radio_send,         // sends a frame
//                                   .etherListen = radio_listen,     // frames to this id are for this core from now on
//                                   .etherUnlisten = radio_unlisten, // frames to this id are no longer for this core
//                                   .allow = allow,                  // whether this caller may use this action
//                                   .random = random32,              // for this side's ids, and the index a host counts from
//                                   PORTAL_CBOR,                     // the packager
//                                   PORTAL_OPERATIONS };             // the library's members
//   static const portal_action actions[] = { { "read", read_celsius } }; // the actions, by name
//   static portals_core core;                                        // all zero, in RAM only
//
//   core.api = &api;                                                 // first; an initialiser would put the whole core in flash
//   portal_expose(&core, "sensor", "a sensor", PORTAL_ACTIONS(actions), NULL); // the core runs its actions
//
//   for (;;) {
//     if (radio_read(frame, &length, &link)) {                       // the ether: a complete frame arrived
//       portal_arrival arrival = portal_arrive(link, 0, frame, length);
//       portal_event event;
//       while (portal_next(&core, &arrival, &event)) handle(&event); // one event at a time
//     }
//     if (timer_fired()) portal_tick(&core);                         // marks what is not acknowledged to be resent
//     portal_flush(&core);                                           // one frame per connection that has something to send
//   }
//
// Call portal_tick from a timer, with a period well above the round-trip time, such as one second: without it,
// a call or a reply whose frame was lost is never resent, and a visitor that disappeared never frees its slot.
//
// THE FRAMES
//
// `unpack` reads an arrived frame as pieces: its head first, then one entry at a time. A frame of another
// version is a single piece, which holds its two ids. Bytes that are not a frame produce no piece, and that
// includes a head whose `from` or `to` is not a valid id.
// `receive` processes one piece. `pack` adds one piece to an outgoing frame. The packager in cbor.c
// writes the frames as CBOR and documents that layout. Nothing else in the core knows the layout, so
// another packager can replace it with no change to the core.
//
// HOW IT BEHAVES
//
//   - Events are requested one at a time, and each request reads one more piece of the frame. There
//     is no list of events.
//   - The core keeps no table of pending calls. A reply event carries the index that the other side sent, so
//     the application must ignore a reply to a call that it did not make or that already has its reply
//     (rule 17). When a connection ends, the application gets one PORTAL_CLOSE, not a reply for each
//     pending call.
//   - What the application ends itself is not reported back to it: leaving, unexposing, a call or a
//     reply of the application's that would need an index above PORTAL_MAX_INDEX, and a reply of the
//     application's that fits in no frame, not even failed. In the last two cases, portal_call returns 0,
//     and portal_reply and portal_fail return false.
//   - Ended frames are sent immediately through `etherSend`. Connection frames are sent at portal_flush,
//     one per connection.
//   - A frame carries as many unacknowledged entries as fit in PORTAL_FRAME_SIZE, oldest first. So an ether may
//     drop a connection frame, or replace it with the next one of the connection, and does not report it.
//   - A connection frame is due when an entry is queued; when this side accepts an entry; when a frame arrives
//     with entries, this side accepts none of them, and no entry of this side is waiting to be acknowledged;
//     when a host gets a frame with sync 0; and at portal_tick, if an entry is waiting. No other frame that
//     arrives gets a response, such as one that only acknowledges. The exception is a link on which this side
//     can send only in the response to a frame, as a host over HTTP: there, every frame of the connection gets a
//     response while an entry of this side is waiting, because the frame that carried the entry may have been
//     dropped, or its response lost. The ether sets `only_responds` for the frames of such a link.
//   - If not every entry fits in a frame, the next frame is due when one arrives that acknowledges some of them.
//   - Nobody is accepted unless `allow` permits it: it is called for every call into what is exposed,
//     starting with `@enter`, and if the table has no `allow`, every such call is rejected with denied.
//   - For a name exposed with actions, the core handles each call itself: it runs the action that the
//     call names and replies with its result, and the application is not notified of that call. A call
//     that names no action gets unknown. A name exposed with no actions passes every call to the
//     application.
//   - A call that the core replies to itself is not accepted while its queue has no room for the
//     reply. The call is resent, like any unacknowledged entry. A reply that can never fit is replaced
//     with failed. A host accepts a call for an action or for the application only while none of its
//     own entries is waiting to be acknowledged, so the action's reply, or one the application gives
//     immediately, finds the queue empty, and an action runs once. Until then, that call is resent too.
//     A visitor accepts a call from the host as soon as it arrives: if both sides waited for each other,
//     two calls that cross would wait forever. That includes `@describe`, which the visitor's
//     application replies to with what the visit provides. A host calls no other reserved name on its
//     visitor: portal_call returns 0 for it, because the visitor's core would reply to it itself, and
//     that reply could wait behind the visitor's own calls forever.
//   - Every call that an action handles gets one reply: what the action queues on the same connection while
//     it runs leaves room for one, at least for failed. If not even failed fits in a frame, because
//     PORTAL_FRAME_SIZE is small and the ids and the numbers are long, the connection ends with failed.
//   - The core has no clock: portal_tick is its only notion of time. A host counts the calls of
//     portal_tick since each visitor's last frame, and after PORTAL_QUIET_TICKS of them the connection
//     is quiet. Being quiet does not end the connection, and its unacknowledged entries are still resent.
//   - When no slot is free, a new visitor gets the slot of a hosted connection that has not opened yet.
//     If there is none, a quiet connection gives up its slot: it ends with gone, its visitor gets the
//     ended frame, and the application gets PORTAL_CLOSE. If there is neither, the new visitor gets the
//     ended frame with failed, and so does a visitor whose id is longer than PORTAL_ID_SIZE, or for whom
//     the reply to `@enter` fits in no frame.
//   - The sender's identity, as reported by the ether, is a number, `who`, which is compared as a number. Each
//     side remembers one for a connection, and drops every later frame of the connection that has another one: a
//     host remembers who sent `@enter`, and a visitor who sent the reply to it.
//   - A frame reaches the core only on a link of its own, or when it is addressed to an id that the
//     core listens for: on a medium shared with other ends, the ether lets nothing else through. So the
//     core responds with the ended frame and gone to every connection frame of a connection it does not know,
//     unless the frame begins a connection.
//   - A frame of another version ends its connection with failed. If the core does not know the connection,
//     it responds with the ended frame and failed if the frame is addressed to a name that it exposes, and
//     does not respond in any other case (rule 20).
//   - A message that is not a text string makes a reply unreadable, and an unreadable reply ends the
//     connection with failed. An unreadable message in the ended frame is dropped.
//
// IN MEMORY
//
//   - A connection, and what is exposed, are each identified by a pointer to their slot. A slot pointer
//     is never NULL.
//   - Ids, names and messages are bytes, as they appear in the frame: `portal_bytes`, or a C string
//     when the application provides one. A body is a packed value, as bytes.
//   - An id is 1 to 36 characters of one byte each, which portal_is_id checks, so 36 bytes hold any id.
//   - The queue is bytes: each entry as it was packed, prefixed with its length in two bytes.
//   - The frame passed to `etherSend` is the core's own buffer, where its next frame is built, so the
//     ether must send it or copy it before it returns.
//
// LIMITATIONS
//
//   - It does not take the other side's frame limit into account: this side limits what it sends, not
//     what it is sent.
//   - Most errors carry no message: the code is sent, but usually not the text.
//   - It does not enter again automatically after a "gone".

#ifndef PORTALS_H
#define PORTALS_H
#define PORTALS_VERSION "0.2.0-beta.1"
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
#define PORTAL_MAX_EXPOSED 2 // names this side can expose at the same time
#endif
#ifndef PORTAL_MAX_CONNECTIONS
#define PORTAL_MAX_CONNECTIONS 4 // connections at the same time, hosted and entered combined
#endif
#ifndef PORTAL_QUEUE_SIZE
#define PORTAL_QUEUE_SIZE PORTAL_FRAME_SIZE // bytes of unacknowledged entries, per connection
#endif
#ifndef PORTAL_FRAME_SIZE
#define PORTAL_FRAME_SIZE 256 // the largest frame this side sends
#endif
#ifndef PORTAL_ID_SIZE
#define PORTAL_ID_SIZE 36 // the longest visitor id this build can store; by default the longest id the frames allow
#endif
#ifndef PORTAL_QUIET_TICKS
#define PORTAL_QUIET_TICKS 8 // calls of portal_tick without a frame from a visitor, after which its connection is quiet
#endif
#ifndef PORTAL_MAX_INDEX
#define PORTAL_MAX_INDEX 4294967295u // the largest index
#endif

// ───────────────────────────────── bytes ─────────────────────────────────────

// A span of text or bytes stored elsewhere. `at` is NULL if there is none.
typedef struct {
  const uint8_t *at;
  size_t length;
} portal_bytes;

// No bytes: no payload, or no message.
#define PORTAL_NONE ((portal_bytes){ NULL, 0 })

// Reads forward through bytes. After anything it cannot read, `at` is NULL and stays NULL.
typedef struct {
  const uint8_t *at, *end;
} portal_reader;

// Writes forward into bytes. If `length` has passed `capacity`, the output did not fit. A writer with
// a capacity of 0 writes nothing and only counts.
typedef struct {
  uint8_t *bytes;
  size_t capacity, length;
} portal_writer;

static inline portal_bytes portal_bytes_of(const char *text);
static inline bool portal_is(portal_bytes text, const char *word);
static inline portal_reader portal_reader_of(portal_bytes bytes);
// Returns whether `text` is an id: 1 to 36 visible ASCII characters, each a single byte from ! to ~. The `from`
// and `to` of a frame are ids, and so is every name an application exposes or enters.
static inline bool portal_is_id(portal_bytes text);

// ───────────────────────────────── values ────────────────────────────────────
// The small part of CBOR that the frames are made of, from the packager in cbor.c. It is public so
// that an action can read and write simple payloads with it.

enum { PORTAL_UINT = 0, PORTAL_NEGATIVE = 1, PORTAL_BYTES = 2, PORTAL_TEXT = 3, PORTAL_LIST = 4, PORTAL_MAP = 5, PORTAL_SIMPLE = 7 };
enum { PORTAL_FALSE = 20, PORTAL_TRUE = 21 }; // the two simple values that represent a boolean

// Returns the number in the head of the next item: an unsigned integer itself, the length of a text
// string or a byte string, the number of items in a list, or the number of pairs in a map.
uint32_t portal_read(portal_reader *reader, uint8_t type);
// Returns the next item, a text string or a byte string.
portal_bytes portal_read_bytes(portal_reader *reader, uint8_t type);
void portal_write(portal_writer *writer, uint8_t type, uint32_t number);
void portal_write_bytes(portal_writer *writer, uint8_t type, portal_bytes bytes);

// A writer over an application buffer: portal_writer w = PORTAL_WRITER(room);
#define PORTAL_WRITER(buffer) ((portal_writer){ (buffer), sizeof(buffer), 0 })
// Returns what a writer wrote, or PORTAL_NONE if it did not fit.
portal_bytes portal_written(const portal_writer *writer);

static inline void portal_write_text(portal_writer *writer, const char *text); // a C string, as a text string
static inline void portal_write_int(portal_writer *writer, int32_t number);    // a signed integer
static inline void portal_write_bool(portal_writer *writer, bool value);
void portal_write_packed(portal_writer *writer, portal_bytes value);           // an already packed value, unchanged
// Returns the next item as a signed integer. An item that is not an integer, or does not fit, fails the reader.
int32_t portal_read_int(portal_reader *reader);
// Returns the next item as true or false: the single byte f4 or f5. Anything else fails the reader.
bool portal_read_bool(portal_reader *reader);

// ───────────────────────────────── events ────────────────────────────────────

// How a call ends, and why a connection ended. `gone` and `timeout` mean the result is unknown.
// PORTAL_LATER is never sent: an action returns it when the application ends the call itself. Its value is far
// from the six codes, and a code read from a frame is never PORTAL_LATER.
typedef enum { PORTAL_OK, PORTAL_DENIED, PORTAL_UNKNOWN, PORTAL_FAILED, PORTAL_GONE, PORTAL_TIMEOUT, PORTAL_LATER = 255 } portal_code;

// Identifies a call. It holds nothing that points into a frame, so it may be kept for a later reply.
typedef struct {
  uint32_t connection; // the value portal_open returned, or the one PORTAL_OPEN carried
  uint32_t index;      // the call's index in that connection
  portal_bytes name;   // the name it concerns: one this side exposes, or the one this side entered
} portal_ref;

// PORTAL_CALL is a call for the application to reply to: a call into a name this side exposes without actions, or
// into its visit. Of the reserved names, which start with @, only `@describe` into a visit reaches the application,
// which replies with what the visit provides. The core replies to every other reserved name itself.
typedef enum {
  PORTAL_CALL = 1, // run `method` with the payload in `body`, then pass `ref` to portal_reply or portal_fail
  PORTAL_REPLY,    // a reply arrived: `ref.index` is the index it names, which may be no call of this side (rule 17)
  PORTAL_OPEN,     // a visitor acknowledged this side's reply to its `@enter`, or this side's portal_open was accepted
  PORTAL_CLOSE,    // a connection that opened has ended, or this side's portal_open ended before it opened
} portal_event_type;

// One event. `method` and `body` point into the frame, so read them before the next event.
typedef struct {
  portal_event_type type; // 0 if nothing happened
  portal_ref ref;
  uint32_t who;        // the sender's identity, as reported by the ether, or 0: it identifies nobody, or `@enter` has no reply yet
  portal_bytes method; // CALL
  portal_code code;    // REPLY, CLOSE
  portal_bytes body;   // a payload for CALL, and for REPLY with code 0; otherwise a message
} portal_event;

// ───────────────────────────────── actions ───────────────────────────────────

// An action. It reads the call (`call->body` is its payload, and `call->who` the sender's identity, as reported
// by the ether) and writes its answer. Its return value decides how the call ends:
//   PORTAL_OK      with one packed value written, or nothing written for no value;
//   another code   with nothing written, or one text string written as the message;
//   PORTAL_LATER   the application ends the call itself later, with portal_reply or portal_fail and a copy of `call->ref`.
// `context` is the pointer its actions were exposed with. While it runs, it must not make the core send, and
// portal_call returns 0 for a call on `call->ref.connection` that would leave no room for the action's own reply.
typedef portal_code (*portal_run)(const portal_event *call, portal_writer *answer, const void *context);

typedef struct {
  const char *name;
  portal_run run;
} portal_action;

// The actions exposed under a name. A set that implements a type sets the type's name: `@describe` then replies
// with that type and lists no actions. If `check` is set, portal_expose calls it with `context`, to ask whether the
// data behind `context` can be served.
typedef struct {
  const char *type;
  const portal_action *actions;
  size_t count;
  bool (*check)(const void *context);
} portal_actions;

// The application's own actions, from its list.
#define PORTAL_ACTIONS(list) ((portal_actions){ NULL, (list), sizeof(list) / sizeof *(list), NULL })
// No actions: every call into what is exposed goes to the application as PORTAL_CALL, and the application replies.
#define PORTAL_NO_ACTIONS ((portal_actions){ NULL, NULL, 0, NULL })

// ───────────────────────────────── functions for the application ─────────────
// Each one calls its member through the core's table.
//
// The method passed to portal_call is copied during the call. Only the name passed to portal_expose or
// portal_open, and the description and actions passed to portal_expose, are kept by pointer, so they must stay
// valid while they are in use.
// They are not thread-safe: call them from one thread at a time, and never from an interrupt.

typedef struct portal_api portal_api;
typedef struct portals_core portals_core;

// Returns true if every member of a table except `allow` is set. An omitted member is NULL: the application
// compiles and runs, and the core jumps to address 0 when it reaches that member. Only `allow` may be omitted,
// and then nobody is accepted. Call it once at startup.
static inline bool portal_complete(const portal_api *api);

// Exposes actions under a name, for visitors to enter. It takes the name, a description (or NULL), the actions,
// and an application pointer that each action receives. The name, the description and the actions are kept by
// pointer, so they must stay valid while the name is exposed. Returns false, and changes nothing, if the name is not a
// valid id, if it is already exposed, if no slot is free, if an action has no function, if its name is missing, empty or
// starts with @, or if the set's `check` returned false. To replace what is exposed under a name, unexpose the name first.
static inline bool portal_expose(portals_core *core, const char *name, const char *description, portal_actions actions,
                                 const void *context);
// Stops exposing the name, and ends every connection under it: each visitor gets the ended frame with gone.
static inline void portal_unexpose(portals_core *core, const char *name);
// Begins a connection with what another core exposes under `name`: makes this side's id and queues the call
// `@enter`. The connection can be used immediately: calls made before it opens wait behind `@enter`. PORTAL_OPEN
// or PORTAL_CLOSE follows. Returns the connection, or 0 if no slot is free, or if the name is not a valid id or
// does not fit in a frame.
static inline uint32_t portal_open(portals_core *core, const char *name, uint32_t link);
// Queues a call. Returns its index, which the PORTAL_REPLY will carry, or 0 if the call could not be queued, if the
// connection has ended, if `method` is empty, or if a host called a reserved name other than `@describe` on its visitor.
static inline uint32_t portal_call(portals_core *core, uint32_t connection, const char *method, portal_bytes payload);
// Ends a call with a value: a packed value, or PORTAL_NONE for no value. The call is one that arrived as
// PORTAL_CALL, or one that an action left for later with PORTAL_LATER: `ref` is the event's, or a copy of it.
// Returns true once the call has ended, with the given value, or with failed if that does not fit in a frame or in
// the queue. Returns false if nothing was queued: either entries of this side are waiting to be acknowledged, and
// the application calls it again once they are, or the connection has ended.
static inline bool portal_reply(portals_core *core, const portal_ref *ref, portal_bytes value);
// Ends a call with an error: one of the five codes other than PORTAL_OK, and a message saying why, or NULL for no
// message. Any other code ends the call with failed. Returns true or false as portal_reply does.
static inline bool portal_fail(portals_core *core, const portal_ref *ref, portal_code code, const char *why);
// Ends a connection from this side by sending the ended frame with gone. Before PORTAL_OPEN, it gives up entering.
static inline void portal_close(portals_core *core, uint32_t connection);
// Sends one frame for each connection that has something to send. Call it once per loop iteration.
static inline void portal_flush(portals_core *core);
// Marks every unacknowledged entry to be resent at the next flush, including an `@enter` that is waiting.
// It is also the core's only clock: a host counts the calls since each visitor's last frame, and after
// PORTAL_QUIET_TICKS of them that connection is quiet, so it gives up its slot to a new visitor when no slot is
// free. Call it from a timer, with a period well above the round-trip time, even on a medium that also resends
// automatically.
static inline void portal_tick(portals_core *core);

// Two ready-made application members: an `allow` that accepts everyone, for an application that intends to, and
// a listen and unlisten that do nothing, for a medium that carries frames for this end only.
bool portal_anyone(const portal_event *call, portals_core *core);
void portal_unshared(portal_bytes id, uint32_t link, portals_core *core);

// The rest of this file is for writing an ether or a packager, or for replacing a member of the table.

// ───────────────────────────────── the state ─────────────────────────────────
// The fields of a core, of what is exposed and of a connection are read and written only through
// these two macros. They are resolved at compile time and cost nothing.

#define getFromState(of, field) ((of)->field)
#define setInState(of, field, value) ((of)->field = (value))

// ───────────────────────────────── pieces ────────────────────────────────────
// A frame, one part at a time: what `unpack` reads and `pack` writes. The bytes a piece refers to are in
// the frame it was read from, or in the data to be packed.

typedef enum {
  PORTAL_PIECE_HEAD = 1, // a connection frame up to its entries: from, to, sync, and the number of entries in `count`
  PORTAL_PIECE_ENDED,    // the connection has ended: from, to, code, and a message in `body`
  PORTAL_PIECE_CALL,     // an entry that calls: index, name, and a payload in `body`
  PORTAL_PIECE_REPLY,    // an entry that replies: index, reply, code, and in `body` a payload for code 0, otherwise a message
  PORTAL_PIECE_PACKED,   // packed only: an already packed entry of this side, in `body`, after `count` others of its frame
  PORTAL_PIECE_FOOT,     // packed only: the end of a connection frame
  PORTAL_PIECE_OTHER_VERSION, // unpacked only: a frame of another version: from and to. `whole` is false, because nothing else is read
} portal_piece_kind;

typedef struct {
  uint8_t kind;           // portal_piece_kind, or 0 if nothing has been read yet
  bool whole;             // unpacked: every part it names could be read. The core decides what that means
  bool only_responds;     // set when the frame arrives: on its link, this side can send only in the response to a frame
  uint32_t link, who;     // where the frame came from, and the sender's identity, as reported by the ether
  uint32_t sync, count;   // from the frame: an entry carries its frame's sync
  uint32_t index, reply, code; // an entry's numbers. A code is kept as it was read
  portal_bytes from, to;  // the frame's ids: an entry carries them too
  portal_bytes name, body;
} portal_piece;

// ───────────────────────────────── the core ──────────────────────────────────

typedef struct {
  uint32_t handle;        // the application's handle for the connection, or 0 if this slot is free
  uint16_t quiet;         // a host's count of portal_tick calls since the visitor's last frame, up to PORTAL_QUIET_TICKS
  bool running;           // an action runs for a call of this connection: what it queues here leaves room for the reply
  bool more;              // entries did not fit in the last frame: the next one that acknowledges some makes a frame due
  portal_bytes name;      // the name of the exposing side: this side's when hosted, the other side's when this side entered
  uint32_t link, who;     // where the other side's latest frame came from, and the sender's identity that this side remembers, or 0
  uint32_t first;         // the index this side started counting from: random when hosted, 1 for a visitor
  uint32_t next, sync;    // this side's next index, and the index of the last entry accepted from the other side
  uint16_t count, length; // this side's unacknowledged entries: how many, and their bytes in `queue`
  bool hosted, opened, dirty; // `dirty`: a frame is due, and portal_flush sends it
  uint8_t id_length;
  char id[PORTAL_ID_SIZE]; // the visitor's id, made by the visitor
  uint8_t queue[PORTAL_QUEUE_SIZE];
} portal_connection;

typedef struct {
  const char *name;
  const char *description; // a description, or NULL
  portal_actions actions;
  const void *context; // the application's pointer, passed to each action
} portal_exposed;

// The scope. Every member except `random` takes the core as its last argument. portals.c describes each one.
struct portal_api {
  // Provided by the application.
  // The frame is the core's own buffer, where its next frame is built: send it or copy it before returning.
  void (*etherSend)(uint32_t link, const uint8_t *frame, size_t length, portals_core *core);
  void (*etherListen)(portal_bytes id, uint32_t link, portals_core *core);   // link 0 means every link
  void (*etherUnlisten)(portal_bytes id, uint32_t link, portals_core *core);
  bool (*allow)(const portal_event *call, portals_core *core); // called for every call into what is exposed, starting with `@enter`. If NULL, nobody is accepted
  // 32 unpredictable random bits. The only member that does not take the core: the bits come from the platform, so
  // the platform's own function, such as arc4random, can be used unchanged.
  uint32_t (*random)(void);

  // The packager.
  bool (*unpack)(portal_reader *from, portal_piece *piece, portals_core *core);     // reads the next piece. Returns false if there is none, or if it is not a frame
  bool (*pack)(portal_writer *into, const portal_piece *piece, portals_core *core); // adds one piece. Returns false if it does not fit

  // Called from outside.
  bool (*expose)(const char *name, const char *description, portal_actions actions, const void *context, portals_core *core);
  void (*unexpose)(const char *name, portals_core *core);
  bool (*receive)(const portal_piece *piece, portal_event *event, portals_core *core);
  uint32_t (*open)(const char *name, uint32_t link, portals_core *core);
  uint32_t (*call)(uint32_t connection, const char *method, portal_bytes payload, portals_core *core);
  bool (*reply)(const portal_ref *ref, portal_code code, portal_bytes body, portals_core *core);
  void (*close)(uint32_t connection, portals_core *core);
  void (*flush)(portals_core *core);
  void (*repeat)(portals_core *core);

  // Internal steps.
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
  const portal_api *api; // the scope. Set by the application before use
  void *context;         // the application's own pointer, for its own members. No library sets it
  void *ether;           // an ether's own pointer, for the table's ether members. ether_plug from ether.h sets it

  // The core's own state. All zero at the start.
  portal_exposed exposed[PORTAL_MAX_EXPOSED];
  portal_connection connections[PORTAL_MAX_CONNECTIONS];
  uint32_t serial;
  uint8_t out[PORTAL_FRAME_SIZE];
};

// An arrived frame while it is being read: the part not read yet, and the last piece read. An entry is
// read over the head, so it carries the head's ids and sync. The application keeps it while it handles
// the frame.
typedef struct {
  portal_reader frame;
  portal_piece piece;
} portal_arrival;

// ───────────────────────────────── functions for an ether ────────────────────

// A complete frame arrived. It is read by portal_next, and must stay in place until then. If this side can send on the link
// only in the response to a frame that arrives, as a host over HTTP, set `piece.only_responds` of the result.
portal_arrival portal_arrive(uint32_t link, uint32_t who, const uint8_t *frame, size_t length);
// Reads the frame's next event. Returns false when there is nothing more.
bool portal_next(portals_core *core, portal_arrival *arrival, portal_event *event);
// A link has ended: every connection the core holds on it ends with `gone` and the message `why` (or no message
// if `why` is NULL), and nothing is sent for it. `told` is called with the PORTAL_CLOSE of each connection the
// application should be notified about (if `told` is NULL, nothing is called). It makes one pass over the core's
// slots, so it returns even if the application enters again on that link from inside `told`.
void portal_link_ended(portals_core *core, uint32_t link, const char *why, void (*told)(const portal_event *event, portals_core *core));

// ───────────────────────────────── the defaults ──────────────────────────────
// The library's own members, and the binary packager's. A table is built from these.

bool portal_op_expose(const char *name, const char *description, portal_actions actions, const void *context, portals_core *core);
void portal_op_unexpose(const char *name, portals_core *core);
bool portal_op_receive(const portal_piece *piece, portal_event *event, portals_core *core);
uint32_t portal_op_open(const char *name, uint32_t link, portals_core *core);
uint32_t portal_op_call(uint32_t connection, const char *method, portal_bytes payload, portals_core *core);
bool portal_op_reply(const portal_ref *ref, portal_code code, portal_bytes body, portals_core *core);
void portal_op_close(uint32_t connection, portals_core *core);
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
  .expose = portal_op_expose, .unexpose = portal_op_unexpose, .receive = portal_op_receive, .open = portal_op_open,            \
  .call = portal_op_call, .reply = portal_op_reply, .close = portal_op_close, .flush = portal_op_flush,                          \
  .repeat = portal_op_repeat, .begin = portal_op_begin, .end = portal_op_end, .push = portal_op_push, .decide = portal_op_decide, \
  .start = portal_op_start, .take = portal_op_take, .confirm = portal_op_confirm, .say = portal_op_say, .over = portal_op_over

#define PORTAL_CBOR .unpack = portal_cbor_unpack, .pack = portal_cbor_pack

// ───────────────────────────────── inline definitions ────────────────────────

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
static inline uint32_t portal_open(portals_core *core, const char *name, uint32_t link) {
  return core->api->open(name, link, core);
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
static inline void portal_close(portals_core *core, uint32_t connection) {
  core->api->close(connection, core);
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
