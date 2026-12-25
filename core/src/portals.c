// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Portals in C: the portals core. portals.h describes what it is and how it is driven.
//
// THE SCOPE, MEMBER BY MEMBER
//
// Every member except `random` takes its arguments followed by the core, and calls the others through
// the core's table: core->api->push(..., core). The library's own members are portal_op_<name> here, and
// the binary packager's are in cbor.c.
//
// Provided by the application
//   etherSend        passes a frame to the medium: it sends the frame, or copies it, before it returns, because
//                    the core builds its next frame in the same buffer
//   etherListen      frames to this id are for this core from now on: a name it exposes, or one of its visits
//   etherUnlisten    frames to this id are no longer for this core
//   allow            returns whether this caller may use this action. Without it, nobody is accepted
//   random           returns 32 unpredictable random bits, for this side's ids and the index a host counts from
//
// The packager
//   unpack           reads the next piece of an arrived frame: its head, then one entry at a time
//   pack             adds one piece to an outgoing frame, or only counts its size
//
// Called from outside
//   expose           exposes actions under a name, and listens for the name
//   unexpose         stops exposing a name; its visitors get the ended frame
//   receive          processes one piece: produces at most one event, and returns whether the next piece of the frame is wanted
//   open             makes this side's id, begins a connection, queues `@enter` and listens for the id
//   call             queues a call
//   reply            queues the result of a call from the other side, or failed if the result can never fit
//   close            ends a connection with gone
//   flush            sends one frame for each connection that has something to send
//   repeat           marks unacknowledged entries to be resent, and counts the ticks since each visitor was last heard from
//
// Internal steps
//   begin            finds a slot for a new connection, and the index it counts from
//   end              forgets a connection, sends the ended frame, notifies the application, stops listening for this side's id
//   push             queues an entry of this side, or ends the connection when no index is left, or when no reply fits in a frame
//   decide           decides who replies to a call from the other side: the core itself, or an action or the application
//   start            processes a connection frame's head: whose it is, what it acknowledges, whether its sync is from another connection.
//                    Also processes a frame of another version
//   take             accepts an entry if it is the next one, or begins a connection with it. A call for an action runs the action
//   confirm          drops the entries of this side that the other side has accepted
//   say              sends this side's sync, with as many of its entries as fit
//   over             sends the ended frame
//
// Plain helpers only compute, look up or write an answer: find, held, quiet, named, mine, theirs, id_of,
// ref_of, same, queued, around, carried, answer_in, describe. The application's side also has two ready-made
// application members: portal_anyone and portal_unshared. The ether's side, at the bottom, turns a frame into
// pieces (portal_arrive and portal_next), and ends the connections held on a link that has ended
// (portal_link_ended).

#include "portals.h"

// The limits the code relies on: this line fails to compile if any of them is violated.
typedef char portal_limits[PORTAL_ID_SIZE >= 16 && PORTAL_ID_SIZE < 256 && PORTAL_MAX_CONNECTIONS < 256 && PORTAL_QUEUE_SIZE < 65536 && PORTAL_QUIET_TICKS < 65536 ? 1 : -1];

// ───────────────────────────────── helpers ───────────────────────────────────

static portal_bytes id_of(const portal_connection *c) {
  return (portal_bytes){ (const uint8_t *)getFromState(c, id), getFromState(c, id_length) };
}
static portal_bytes mine(const portal_connection *c) {
  return getFromState(c, hosted) ? getFromState(c, name) : id_of(c);
}
static portal_bytes theirs(const portal_connection *c) {
  return getFromState(c, hosted) ? id_of(c) : getFromState(c, name);
}
static portal_ref ref_of(const portal_connection *c, uint32_t index) {
  return (portal_ref){ getFromState(c, handle), index, getFromState(c, name) };
}
static bool same(portal_bytes one, portal_bytes other) {
  return one.length == other.length && (!one.length || memcmp(one.at, other.at, one.length) == 0);
}

// Returns the connection a handle refers to, while it lasts. A handle is a serial number in the upper bits
// and the slot's index plus one in the low byte, so it is never 0, and a slot that is reused gets a new one.
static portal_connection *held(portals_core *core, uint32_t handle) {
  size_t place = (handle & 255) - 1; // wraps around for 0, and then it is no slot
  return place < PORTAL_MAX_CONNECTIONS && getFromState(&getFromState(core, connections)[place], handle) == handle
           ? &getFromState(core, connections)[place]
           : NULL;
}

// Returns the connection a frame refers to: `to` is this side's id in it, and `from` is the other side's.
static portal_connection *find(portals_core *core, portal_bytes to, portal_bytes from) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (getFromState(c, handle) && same(mine(c), to) && same(theirs(c), from)) return c;
  }
  return NULL;
}

// Returns a hosted connection whose visitor has not been heard from for PORTAL_QUIET_TICKS calls of portal_tick.
static portal_connection *quiet(portals_core *core) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (getFromState(c, handle) && getFromState(c, hosted) && getFromState(c, quiet) == PORTAL_QUIET_TICKS) return c;
  }
  return NULL;
}

// Returns what is exposed under a name, or NULL.
static portal_exposed *named(portals_core *core, portal_bytes name) {
  for (size_t i = 0; i < PORTAL_MAX_EXPOSED; i++) {
    portal_exposed *exposed = &getFromState(core, exposed)[i];
    if (getFromState(exposed, name) && portal_is(name, getFromState(exposed, name))) return exposed;
  }
  return NULL;
}

// Returns an entry of this side from the queue, as it was packed. The core stores its length in front of it.
static portal_bytes queued(const uint8_t *at) {
  uint16_t length;
  memcpy(&length, at, sizeof length);
  return (portal_bytes){ at + sizeof length, length };
}

// Returns the number of bytes a frame of this connection needs in addition to its entries, when it carries
// `count` of them with this `sync`. `pack` counts them, with a writer that has a capacity of 0.
static size_t around(portals_core *core, const portal_connection *c, uint32_t sync, uint32_t count) {
  portal_writer w = { NULL, 0, 0 };
  portal_piece piece = { .kind = PORTAL_PIECE_HEAD, .from = mine(c), .to = theirs(c), .sync = sync, .count = count };
  core->api->pack(&w, &piece, core);
  piece.kind = PORTAL_PIECE_FOOT;
  core->api->pack(&w, &piece, core);
  return w.length;
}

// Returns the number of bytes an entry of this side takes in a frame, after `before` others.
static size_t carried(portals_core *core, portal_bytes entry, uint32_t before) {
  portal_writer w = { NULL, 0, 0 };
  portal_piece piece = { .kind = PORTAL_PIECE_PACKED, .count = before, .body = entry };
  core->api->pack(&w, &piece, core);
  return w.length;
}

// Returns an answer written into the core's buffer, as the body of its reply: the value for code 0, and for any
// other code the text string in it, which is the message. An answer that does not fit in the buffer becomes
// failed, with no message.
static portal_bytes answer_in(const portal_writer *w, portal_code *code) {
  bool fits = w->length <= w->capacity;
  portal_reader message = portal_reader_of((portal_bytes){ w->bytes, fits ? w->length : 0 });
  if (!fits) *code = PORTAL_FAILED;
  portal_bytes body = *code ? portal_read_bytes(&message, PORTAL_TEXT) : (portal_bytes){ w->bytes, w->length };
  return body.length ? body : PORTAL_NONE;
}

// Writes the reply to `@describe` for a name this side exposes: { "id": name, "description": description, "actions": { action: {}, ... } },
// with the actions in the order of their list. Actions that implement a type include it, and list no actions:
// { "id": name, "description": description, "type": type, "actions": {} }.
static void describe(const portal_exposed *exposed, portal_writer *w) {
  const portal_actions *actions = &getFromState(exposed, actions);
  const char *description = getFromState(exposed, description); // NULL if there is none, and then an empty string is written
  const char *const said[] = { "id", getFromState(exposed, name), "description", description ? description : "", "type", actions->type };
  uint32_t pairs = actions->type ? 3 : 2; // before "actions"
  portal_write(w, PORTAL_MAP, pairs + 1);
  for (size_t i = 0; i < 2 * pairs; i++) portal_write_text(w, said[i]);
  portal_write_text(w, "actions");
  portal_write(w, PORTAL_MAP, actions->type ? 0 : (uint32_t)actions->count);
  for (size_t i = 0; !actions->type && i < actions->count; i++) {
    portal_write_text(w, actions->actions[i].name);
    portal_write(w, PORTAL_MAP, 0);
  }
}

// ───────────────────────────────── connections ───────────────────────────────

// Returns a slot for a new connection: a free one, or failing that a hosted one that has not opened,
// which a host may forget at any time.
portal_connection *portal_op_begin(portal_bytes name, bool hosted, uint32_t link, uint32_t who, portals_core *core) {
  portal_connection *c = NULL;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS && (!c || getFromState(c, handle)); i++) {
    portal_connection *at = &getFromState(core, connections)[i];
    if (!getFromState(at, handle) || (!c && getFromState(at, hosted) && !getFromState(at, opened))) c = at;
  }
  if (!c) return NULL;
  setInState(core, serial, getFromState(core, serial) + 1);
  setInState(c, handle, getFromState(core, serial) << 8 | (uint32_t)(c - getFromState(core, connections) + 1));
  setInState(c, name, name);
  setInState(c, link, link);
  setInState(c, who, who);
  setInState(c, hosted, hosted);
  setInState(c, opened, false);
  setInState(c, dirty, false);
  setInState(c, more, false);
  setInState(c, quiet, 0);
  setInState(c, count, 0);
  setInState(c, length, 0);
  setInState(c, sync, 0);
  setInState(c, id_length, 0);
  setInState(c, first, hosted ? 1 + (core->api->random() & 0xFFFF) : 1); // 16 random bits
  setInState(c, next, getFromState(c, first));
  return c;
}

// Forgets a connection. If `answer` is true, the other side gets the ended frame with `code`. The application
// gets PORTAL_CLOSE in `event` if the connection had opened or is this side's own visit. Without an `event`, the
// application ended the connection itself, and is not notified.
void portal_op_end(portal_connection *c, portal_event *event, portal_code code, portal_bytes message, bool answer,
                   portals_core *core) {
  if (answer) core->api->over(getFromState(c, link), mine(c), theirs(c), code, message, core);
  if (event && (getFromState(c, opened) || !getFromState(c, hosted)))
    *event = (portal_event){ PORTAL_CLOSE, ref_of(c, 0), getFromState(c, who), PORTAL_NONE, code, message };
  if (!getFromState(c, hosted)) core->api->etherUnlisten(id_of(c), getFromState(c, link), core);
  setInState(c, handle, 0);
}

// Queues an entry of this side. Returns false if there is no room for it now, if it can never fit in a frame,
// or if the connection has ended: with gone because no index is left, or with failed because not even a reply with
// no body fits in a frame. A host may run into those last cases with a reply, after the action has run.
bool portal_op_push(portal_connection *c, portal_event *event, portal_bytes method, uint32_t reply, portal_code code,
                    portal_bytes body, portals_core *core) {
  uint32_t index = getFromState(c, next);
  if (index - 1u >= PORTAL_MAX_INDEX) {
    core->api->end(c, event, PORTAL_GONE, portal_bytes_of("index limit reached"), true, core);
    return false;
  }
  portal_piece entry = { .kind = method.at ? PORTAL_PIECE_CALL : PORTAL_PIECE_REPLY, .index = index, .name = method, .reply = reply,
                         .code = code, .body = body };
  portal_writer w = { NULL, 0, 0 };
  core->api->pack(&w, &entry, core); // only counts the size
  size_t at = getFromState(c, length);
  uint16_t size = (uint16_t)w.length;
  if (getFromState(c, running)) { // an action queues this: the reply to its own call needs room too, at least for failed
    portal_piece failed = { .kind = PORTAL_PIECE_REPLY, .index = PORTAL_MAX_INDEX, .reply = PORTAL_MAX_INDEX, .code = PORTAL_FAILED };
    w.length += sizeof size;
    core->api->pack(&w, &failed, core);
  }
  if (sizeof size + w.length > sizeof getFromState(c, queue) - at) return false;
  memcpy(getFromState(c, queue) + at, &size, sizeof size);
  w = (portal_writer){ getFromState(c, queue) + at + sizeof size, size, 0 };
  core->api->pack(&w, &entry, core);
  if (around(core, c, PORTAL_MAX_INDEX, 1) + carried(core, queued(getFromState(c, queue) + at), 0) > sizeof getFromState(core, out)) {
    if (!method.at && !body.at) core->api->end(c, event, PORTAL_FAILED, PORTAL_NONE, true, core); // no smaller reply can replace it
    return false;
  }
  setInState(c, length, (uint16_t)(at + sizeof size + size));
  setInState(c, count, (uint16_t)(getFromState(c, count) + 1));
  setInState(c, next, index + 1);
  setInState(c, dirty, true);
  return true;
}

// Drops the entries of this side that the other side has accepted. Returns true if any were dropped.
bool portal_op_confirm(portal_connection *c, uint32_t sync, portals_core *core) {
  (void)core;
  uint32_t oldest = getFromState(c, next) - getFromState(c, count), taken = sync < oldest ? 0 : sync - oldest + 1;
  if (taken > getFromState(c, count)) taken = getFromState(c, count);
  const uint8_t *at = getFromState(c, queue);
  for (uint32_t i = 0; i < taken; i++) {
    portal_bytes entry = queued(at);
    at = entry.at + entry.length;
  }
  setInState(c, length, (uint16_t)(getFromState(c, length) - (at - getFromState(c, queue))));
  memmove(getFromState(c, queue), at, getFromState(c, length));
  setInState(c, count, (uint16_t)(getFromState(c, count) - taken));
  return taken > 0;
}

// Sends this side's sync, which is how far it has accepted the other side's entries, and as many of its
// own entries as fit, oldest first. Until `@enter` gets its reply, a visitor's frame carries only `@enter`.
void portal_op_say(portal_connection *c, portals_core *core) {
  uint32_t sync = getFromState(c, sync), fit = 0;
  uint32_t most = getFromState(c, hosted) || getFromState(c, opened) ? getFromState(c, count) : 1;
  const uint8_t *at = getFromState(c, queue);
  for (size_t entries = 0; fit < most; fit++) {
    portal_bytes entry = queued(at);
    size_t more = entries + carried(core, entry, fit);
    if (around(core, c, sync, fit + 1) + more > sizeof getFromState(core, out)) break;
    entries = more;
    at = entry.at + entry.length;
  }
  portal_writer w = { getFromState(core, out), sizeof getFromState(core, out), 0 };
  portal_piece piece = { .kind = PORTAL_PIECE_HEAD, .from = mine(c), .to = theirs(c), .sync = sync, .count = fit };
  core->api->pack(&w, &piece, core);
  piece.kind = PORTAL_PIECE_PACKED;
  for (at = getFromState(c, queue), piece.count = 0; piece.count < fit; piece.count++) {
    piece.body = queued(at);
    core->api->pack(&w, &piece, core);
    at = piece.body.at + piece.body.length;
  }
  piece.kind = PORTAL_PIECE_FOOT;
  if (core->api->pack(&w, &piece, core)) core->api->etherSend(getFromState(c, link), w.bytes, w.length, core);
  setInState(c, dirty, false);
  setInState(c, more, fit < most);
}

// Sends the ended frame. A message that does not fit is dropped.
void portal_op_over(uint32_t link, portal_bytes from, portal_bytes to, portal_code code, portal_bytes message, portals_core *core) {
  portal_writer w = { getFromState(core, out), sizeof getFromState(core, out), 0 };
  portal_piece ended = { .kind = PORTAL_PIECE_ENDED, .from = from, .to = to, .code = code, .body = message };
  if (core->api->pack(&w, &ended, core)) core->api->etherSend(link, w.bytes, w.length, core);
  else if (message.at) core->api->over(link, from, to, code, PORTAL_NONE, core);
}

// ───────────────────────────────── frames in ─────────────────────────────────

// Decides who replies to a call from the other side. Returns true if the core replies to it itself, with the
// reply in the event's `code` and `body`. Returns false if an action or the application must run it. For a call
// into what this side exposes, `allow` is asked first, and with no `allow` the call is denied. A host replies to
// `@describe` itself, with what it exposes under the name. A call to `@describe` into a visit goes to the
// application, like any other call into the visit: the core holds no description of what a visitor provides.
// `allow` may end the connection, for example by unexposing the name. Then the result has no meaning: `take`
// drops the call.
bool portal_op_decide(const portal_connection *c, portal_event *call, portals_core *core) {
  portal_exposed *exposed = getFromState(c, hosted) ? named(core, getFromState(c, name)) : NULL;
  portal_writer w = { getFromState(core, out), sizeof getFromState(core, out), 0 };
  if (exposed && !(core->api->allow && core->api->allow(call, core))) call->code = PORTAL_DENIED;
  else if (portal_is(call->method, "@enter")) call->code = PORTAL_FAILED;
  else if (exposed && getFromState(exposed, name) && portal_is(call->method, "@describe")) call->code = PORTAL_OK, describe(exposed, &w);
  else if (portal_is(call->method, "@describe")) return false; // into a visit: the application replies to it
  else if (call->method.length && call->method.at[0] == '@') call->code = PORTAL_UNKNOWN; // any other name that starts with @ is reserved, and unknown here
  else return false;
  call->body = answer_in(&w, &call->code);
  return true;
}

// Processes the head of a connection frame. A readable head whose sync is not from another connection means
// that the other side was heard from: its connection is no longer quiet. Returns true if the frame's entries are wanted.
// A frame of another version ends a connection that this side knows, like a head that cannot be read. If this side does
// not know the connection, it responds with the ended frame and failed only if the frame is addressed to a name that it
// exposes.
bool portal_op_start(portal_connection *c, const portal_piece *head, portal_event *event, portals_core *core) {
  uint32_t sync = head->sync;
  if (!c) { // a connection this side does not know: only a frame that may begin a connection goes on, to its first entry
    bool exposed = named(core, head->to), other = head->kind == PORTAL_PIECE_OTHER_VERSION;
    if (exposed && head->whole && !sync && head->count) return true;
    if (exposed || !other) core->api->over(head->link, head->to, head->from, other ? PORTAL_FAILED : PORTAL_GONE, PORTAL_NONE, core);
    return false;
  }
  bool hosted = getFromState(c, hosted);
  if (hosted) setInState(c, link, head->link); // reply on the link the other side's latest frame came from
  if (!head->whole || sync > PORTAL_MAX_INDEX) { // a head that cannot be read, or a frame of another version
    core->api->end(c, event, PORTAL_FAILED, PORTAL_NONE, true, core);
    return false;
  }
  // A `sync` that is not the index of an entry this side sent in this connection comes from another connection. Until
  // `@enter` has its reply, a visitor has sent nothing else, and a host gets sync 0.
  uint32_t first = getFromState(c, first), last = hosted || getFromState(c, opened) ? getFromState(c, next) - 1 : first;
  if (!(hosted && !sync) && sync - first > last - first) {
    core->api->end(c, event, PORTAL_GONE, PORTAL_NONE, true, core);
    return false;
  }
  setInState(c, quiet, 0); // the other side was heard from
  // The other side has these entries, so stop sending them. A visitor keeps `@enter` until it gets its reply.
  bool confirmed = (hosted || getFromState(c, opened)) && core->api->confirm(c, sync, core);
  // Whether this frame makes one due. For an entry that this side accepts, `take` does.
  //   - Entries did not fit in the last frame, and this one acknowledges some of those that did. One that acknowledges
  //     none makes no frame due: those that did fit may still be in transit.
  //   - A host gets sync 0: the visitor has not accepted the reply to `@enter`.
  //   - The frame has entries, and no entry of this side is waiting. If this side accepts none of them, its last sync did
  //     not arrive.
  //   - An entry of this side is waiting, and this side can send only in the response to this frame, as over HTTP. The
  //     entry was queued while no request was open, or the response that carried it may be lost.
  // No other frame makes one due. If each did, every frame in transit would cause another one for as long as calls follow
  // each other. While an entry of this side is waiting, the next portal_tick resends it, with the sync.
  bool waits = getFromState(c, count) != 0;
  if ((getFromState(c, more) && confirmed) || (hosted && !sync) || (waits ? head->only_responds : head->count != 0)) setInState(c, dirty, true);
  if (!hosted) return true;
  if (!sync) return false; // a host accepts nothing from sync 0
  if (getFromState(c, opened)) return true;
  setInState(c, opened, true); // the first frame that acknowledges an entry of this side
  *event = (portal_event){ PORTAL_OPEN, ref_of(c, 0), head->who, PORTAL_NONE, PORTAL_OK, PORTAL_NONE };
  return true;
}

// Processes an entry, which is accepted if it is the next one. Returns true if the next entry of the frame is
// wanted. A host accepts a call for the application only while none of its own entries is waiting to be
// acknowledged. A frame that begins a connection and finds no free slot gets the slot of a quiet connection,
// which ends with gone.
bool portal_op_take(portal_connection *c, const portal_piece *entry, portal_event *event, portals_core *core) {
  if (!c) {
    // The first entry of a frame that may begin a connection. An entry of a connection that ended
    // earlier in this frame is not read.
    portal_exposed *exposed = named(core, entry->to);
    if (!exposed || entry->sync) return false;
    if (entry->index != 1 || !portal_is(entry->name, "@enter")) { // only `@enter` at index 1 begins a connection
      core->api->over(entry->link, entry->to, entry->from, PORTAL_GONE, PORTAL_NONE, core);
      return false;
    }
    // A frame that begins a connection. A rejected visitor (with no `allow`, every visitor is rejected) gets
    // the ended frame, and nothing is kept.
    portal_event asked = { PORTAL_CALL, { 0, 1, portal_bytes_of(getFromState(exposed, name)) }, entry->who, entry->name, PORTAL_OK, PORTAL_NONE };
    bool allowed = core->api->allow && core->api->allow(&asked, core);
    exposed = named(core, entry->to); // none if `allow` unexposed the name
    bool fits = exposed && entry->from.length <= PORTAL_ID_SIZE;
    c = allowed && fits ? core->api->begin(asked.ref.name, true, entry->link, entry->who, core) : NULL;
    portal_connection *old = allowed && fits && !c ? quiet(core) : NULL;
    if (old) { // no slot is free: a quiet connection gives up its slot
      core->api->end(old, event, PORTAL_GONE, PORTAL_NONE, true, core);
      c = core->api->begin(asked.ref.name, true, entry->link, entry->who, core);
    }
    if (!c) { // rejected, no longer exposed, no free slot, or an id too long to store
      core->api->over(entry->link, entry->to, entry->from, !allowed ? PORTAL_DENIED : exposed ? PORTAL_FAILED : PORTAL_GONE, PORTAL_NONE, core);
      return false;
    }
    memcpy(getFromState(c, id), entry->from.at, entry->from.length);
    setInState(c, id_length, (uint8_t)entry->from.length);
    setInState(c, sync, 1);
    // The reply to `@enter`, numbered from the random first index. If it fits in no frame, `push` ends the connection: the
    // visitor gets the ended frame with failed, and nothing is kept.
    core->api->push(c, NULL, PORTAL_NONE, 1, PORTAL_OK, PORTAL_NONE, core);
    return false;
  }
  if (entry->index - 1u >= PORTAL_MAX_INDEX) { // an index that cannot be read
    core->api->end(c, event, PORTAL_FAILED, PORTAL_NONE, true, core);
    return false;
  }
  // A duplicate, or an entry that arrives early, is skipped by its index alone. A visitor that is
  // entering accepts the reply to `@enter` whatever its index, and nothing else.
  bool call = entry->kind == PORTAL_PIECE_CALL, entering = !getFromState(c, hosted) && !getFromState(c, opened);
  if (entering ? entry->reply != 1 : entry->index != getFromState(c, sync) + 1) return true;
  // An entry that cannot be read ends the connection: the entries before it stay accepted, and nothing after it is read.
  if (!entry->whole || (call ? !entry->name.length : entry->reply - 1u >= PORTAL_MAX_INDEX)) {
    core->api->end(c, event, PORTAL_FAILED, PORTAL_NONE, true, core);
    return false;
  }
  if (entering) setInState(c, who, entry->who); // from here on, `receive` drops every frame of the connection from another sender
  *event = (portal_event){ call ? PORTAL_CALL : PORTAL_REPLY, ref_of(c, call ? entry->index : entry->reply), getFromState(c, who),
                           entry->name, entry->code > PORTAL_TIMEOUT ? PORTAL_FAILED : (portal_code)entry->code, entry->body }; // a code above 5 is read as failed
  bool decided = call && core->api->decide(c, event, core);
  if (getFromState(c, handle) != event->ref.connection) { // `allow` ended the connection, and the call with it
    *event = (portal_event){ 0 };
    return false;
  }
  if (decided) {
    // The core's own answer. While its queue has no room for it, the call is not accepted: it is
    // resent, and so is the rest of the frame. An answer that can never fit becomes failed.
    bool answered = core->api->push(c, event, PORTAL_NONE, entry->index, event->code, event->body, core);
    if (!answered && getFromState(c, handle) && !getFromState(c, count))
      answered = core->api->push(c, event, PORTAL_NONE, entry->index, PORTAL_FAILED, PORTAL_NONE, core);
    if (!getFromState(c, handle)) return false; // `push` ended the connection: the event holds PORTAL_CLOSE
    if (answered) setInState(c, sync, entry->index);
    *event = (portal_event){ 0 };
    return answered;
  }
  // A call for an action or for the application gets one reply, and that reply must find room. So a host
  // accepts the call only while none of its own entries is waiting to be acknowledged: the reply then finds the
  // queue empty. Until then, the call is not accepted. It is resent, and so is the rest of the frame.
  if (call && getFromState(c, hosted) && getFromState(c, count)) {
    *event = (portal_event){ 0 };
    return false;
  }
  setInState(c, sync, entry->index);
  setInState(c, dirty, true); // the other side gets this side's sync, also when nothing else follows
  portal_exposed *exposed = call && getFromState(c, hosted) ? named(core, getFromState(c, name)) : NULL;
  if (exposed && getFromState(exposed, actions).count) {
    // The action runs with the pointer its actions were exposed with, and its result is queued like the core's
    // own answers: the application is not notified of the call. A call that names no action gets unknown. An
    // answer that cannot be queued, because it fits in no frame or a call the action made left no room, becomes
    // failed. While the action runs, `push` keeps room for that.
    const portal_actions *actions = &getFromState(exposed, actions);
    size_t at = 0;
    while (at < actions->count && !portal_is(entry->name, actions->actions[at].name)) at++;
    portal_writer w = { getFromState(core, out), sizeof getFromState(core, out), 0 };
    setInState(c, running, true);
    portal_code code = at < actions->count ? actions->actions[at].run(event, &w, getFromState(exposed, context)) : PORTAL_UNKNOWN;
    setInState(c, running, false);
    portal_bytes body = answer_in(&w, &code);
    bool answers = code != PORTAL_LATER && getFromState(c, handle) == event->ref.connection; // a call the action made may have ended it
    *event = (portal_event){ 0 };
    if (answers && !core->api->push(c, event, PORTAL_NONE, entry->index, code, body, core) && getFromState(c, handle))
      core->api->push(c, event, PORTAL_NONE, entry->index, PORTAL_FAILED, PORTAL_NONE, core);
    return getFromState(c, handle) != 0; // ended: if `push` ended it, the event holds PORTAL_CLOSE
  }
  if (!entering) return true;
  // An error means that this side is rejected, and its ended frame passes the error on. A payload is not read.
  if (event->code) {
    core->api->end(c, event, event->code, event->body, true, core);
    return false;
  }
  setInState(c, opened, true);
  core->api->confirm(c, 1, core); // `@enter` has its reply, so it leaves the queue
  event->type = PORTAL_OPEN;
  event->ref.index = 0;
  event->body = PORTAL_NONE;
  return true;
}

// Processes one piece of a frame. Returns true if the next piece of the same frame is wanted. Nothing is kept
// between two pieces: each identifies its connection by the frame's ids, which are valid ids, because the
// packager produces no piece for bytes that are not a frame.
bool portal_op_receive(const portal_piece *piece, portal_event *event, portals_core *core) {
  portal_connection *c = find(core, piece->to, piece->from);
  // The right ids, but the ether reports a sender other than the one that this side remembers. A visitor remembers one once it has entered.
  if (c && (getFromState(c, hosted) || getFromState(c, opened)) && getFromState(c, who) != piece->who) return false;
  if (piece->kind == PORTAL_PIECE_HEAD || piece->kind == PORTAL_PIECE_OTHER_VERSION) return core->api->start(c, piece, event, core);
  if (piece->kind != PORTAL_PIECE_ENDED) return core->api->take(c, piece, event, core);
  // The ended frame ends the connection, and nothing responds to it.
  if (c) core->api->end(c, event, piece->code - 1u < PORTAL_TIMEOUT ? (portal_code)piece->code : PORTAL_FAILED, piece->body, false, core);
  return false;
}

// ───────────────────────────────── the application's side ────────────────────

bool portal_op_expose(const char *name, const char *description, portal_actions actions, const void *context, portals_core *core) {
  portal_bytes text = portal_bytes_of(name);
  if (!portal_is_id(text)) return false; // a name is an id in the frames
  if (named(core, text)) return false; // exposed already: what is exposed stays as it is, with its visitors
  for (size_t i = 0; i < actions.count; i++) { // an action name is not empty, and those that start with @ are reserved
    const char *action = actions.actions[i].name;
    if (!action || !*action || *action == '@' || !actions.actions[i].run) return false;
  }
  if (actions.check && !actions.check(context)) return false;
  portal_exposed *exposed = NULL;
  for (size_t i = 0; !exposed && i < PORTAL_MAX_EXPOSED; i++)
    if (!getFromState(&getFromState(core, exposed)[i], name)) exposed = &getFromState(core, exposed)[i];
  if (!exposed) return false;
  core->api->etherListen(text, 0, core);
  setInState(exposed, name, name);
  setInState(exposed, description, description);
  setInState(exposed, actions, actions);
  setInState(exposed, context, context);
  return true;
}

void portal_op_unexpose(const char *name, portals_core *core) {
  portal_exposed *exposed = named(core, portal_bytes_of(name));
  if (!exposed) return;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (getFromState(c, handle) && getFromState(c, hosted) && portal_is(getFromState(c, name), name))
      core->api->end(c, NULL, PORTAL_GONE, portal_bytes_of("closed"), true, core);
  }
  setInState(exposed, name, NULL);
  core->api->etherUnlisten(portal_bytes_of(name), 0, core);
}

bool portal_anyone(const portal_event *call, portals_core *core) {
  (void)call, (void)core;
  return true;
}

void portal_unshared(portal_bytes id, uint32_t link, portals_core *core) {
  (void)id, (void)link, (void)core;
}

uint32_t portal_op_open(const char *name, uint32_t link, portals_core *core) {
  portal_bytes text = portal_bytes_of(name);
  if (!portal_is_id(text)) return 0; // a name is an id in the frames
  portal_connection *c = core->api->begin(text, false, link, 0, core);
  if (!c) return 0;
  for (size_t i = 0; i < 16; i++) getFromState(c, id)[i] = "0123456789abcdef"[core->api->random() & 15]; // 64 random bits, as 16 hex digits
  setInState(c, id_length, 16);
  if (!core->api->push(c, NULL, portal_bytes_of("@enter"), 0, PORTAL_OK, PORTAL_NONE, core)) {
    setInState(c, handle, 0); // the name does not fit in a frame
    return 0;
  }
  core->api->etherListen(id_of(c), link, core);
  return getFromState(c, handle);
}

// An action name is not empty: the other side could not read the call, and would end the connection.
// A host calls one reserved name on its visitor, `@describe`, which the visitor's application replies to like any
// other call. It does not call another reserved name: the visitor's core would reply to it itself, and that reply
// waits for room behind the visitor's own calls, which the host accepts only once its own call is acknowledged.
uint32_t portal_op_call(uint32_t connection, const char *method, portal_bytes payload, portals_core *core) {
  portal_connection *c = held(core, connection);
  if (!c || !method[0] || (getFromState(c, hosted) && method[0] == '@' && !portal_is(portal_bytes_of(method), "@describe"))) return 0;
  return core->api->push(c, NULL, portal_bytes_of(method), 0, PORTAL_OK, payload, core) ? getFromState(c, next) - 1 : 0;
}

// A reply that finds no room while no entry of this side is waiting to be acknowledged is too large for the
// queue or for a frame, so failed takes its place.
bool portal_op_reply(const portal_ref *ref, portal_code code, portal_bytes body, portals_core *core) {
  portal_connection *c = held(core, ref->connection);
  if (!c) return false;
  if (core->api->push(c, NULL, PORTAL_NONE, ref->index, code, body, core)) return true;
  return getFromState(c, handle) && !getFromState(c, count) && core->api->push(c, NULL, PORTAL_NONE, ref->index, PORTAL_FAILED, PORTAL_NONE, core);
}

void portal_op_close(uint32_t connection, portals_core *core) {
  portal_connection *c = held(core, connection);
  if (c) core->api->end(c, NULL, PORTAL_GONE, portal_bytes_of("left"), true, core);
}

void portal_op_flush(portals_core *core) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (getFromState(c, handle) && getFromState(c, dirty)) core->api->say(c, core);
  }
}

// Marks unacknowledged entries to be resent, on every connection, quiet or not. It is the
// core's only clock: a host counts the calls since each visitor's last frame, up to PORTAL_QUIET_TICKS. A
// visitor's own connection is marked without a count.
void portal_op_repeat(portals_core *core) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (!getFromState(c, handle)) continue;
    if (getFromState(c, hosted) && getFromState(c, quiet) < PORTAL_QUIET_TICKS) setInState(c, quiet, (uint16_t)(getFromState(c, quiet) + 1));
    if (getFromState(c, count)) setInState(c, dirty, true);
  }
}

// ───────────────────────────────── the ether's side ──────────────────────────
// `unpack` splits a frame into pieces, and each piece goes to `receive`, until a piece is not wanted. A link that
// has ended ends its connections through `end`, in one pass, and sends nothing.

portal_arrival portal_arrive(uint32_t link, uint32_t who, const uint8_t *frame, size_t length) {
  return (portal_arrival){ { frame, frame ? frame + length : frame }, { .link = link, .who = who } };
}

bool portal_next(portals_core *core, portal_arrival *arrival, portal_event *event) {
  while (core->api->unpack(&arrival->frame, &arrival->piece, core)) {
    *event = (portal_event){ 0 };
    if (!core->api->receive(&arrival->piece, event, core)) arrival->frame = (portal_reader){ NULL, NULL }; // the rest is not read
    if (event->type) return true;
  }
  arrival->frame = (portal_reader){ NULL, NULL };
  return false;
}

void portal_link_ended(portals_core *core, uint32_t link, const char *why, void (*told)(const portal_event *event, portals_core *core)) {
  portal_bytes message = why ? portal_bytes_of(why) : PORTAL_NONE;
  for (size_t at = 0; at < PORTAL_MAX_CONNECTIONS; at++) {
    portal_connection *c = &getFromState(core, connections)[at];
    portal_event event = { 0 };
    if (!getFromState(c, handle) || getFromState(c, link) != link) continue;
    core->api->end(c, &event, PORTAL_GONE, message, false, core);
    if (event.type && told) told(&event, core);
  }
}
