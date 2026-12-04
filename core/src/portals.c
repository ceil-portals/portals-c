// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Portals in C: the portals core. portals.h says what it is and how it is driven.
//
// THE SCOPE, MEMBER BY MEMBER
//
// Every member but `random` takes its arguments and then the core, and calls the others through
// the core's table: core->api->push(..., core). The library's own are portal_op_<name> here, and the
// binary packager's are in cbor.c.
//
// Given by the program
//   etherSend        hands a frame to the medium: sends it, or copies it, before it returns, as the
//                    core builds its next frame in the same buffer
//   etherListen      frames to this id are for this core from now on: a name I expose, or a visit of mine
//   etherUnlisten    and no longer
//   allow            may this caller use this action. Without it, nobody gets in
//   random           32 bits nobody can guess: my ids, and the index a host counts from
//
// The packager
//   unpack           the next piece of a frame that arrived: its head, then one entry at a time
//   pack             adds one piece to a frame that leaves, or only counts it
//
// Asked from outside
//   expose           exposes actions under a name, and listens for the name
//   unexpose         takes it back: its visitors get the ended frame
//   receive          takes one piece: at most one event, and whether the next piece of the frame is wanted
//   enter            makes my id, begins a connection, queues `@enter` and listens for the id
//   call             queues a call
//   reply            queues what a call of theirs came to, or failed when that can never fit
//   leave            ends a connection with gone
//   flush            sends one frame for each connection that has something to say
//   repeat           marks what is not confirmed, to be said again, and counts since each visitor was heard
//
// Inner steps
//   begin            a place for a new connection, and the index it counts from
//   end              forgets a connection, sends the ended frame, tells the program, stops listening for my id
//   push             queues an entry of mine, or ends the connection when no number is left
//   decide           what a call of theirs comes to: the core's own answer, or an action's or the program's to run
//   start            takes the head of a connection frame: whose it is, what they confirmed, whether its sync is from another connection
//   take             takes an entry when it comes next, or begins a connection with it. A call for an action runs it
//   confirm          drops the entries of mine they have taken
//   say              sends where I stand, with as many of my entries as fit
//   over             sends the ended frame
//
// Plain helpers only work out, look up or write an answer: find, held, quiet, named, mine, theirs, id_of,
// ref_of, same, queued, around, carried, answer_in, describe. The program's side also has two of the program's members
// ready: portal_anyone and portal_unshared. The ether's side, at the bottom, turns a frame into pieces,
// portal_arrive and portal_next, and ends what a link that is over held: portal_link_ended.

#include "portals.h"

// The limits the code relies on: this line does not compile when one of them is broken.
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

// The connection a handle stands for, while it lasts. A handle is a serial number over the place
// plus one, so it is never 0 and a place that is used again gets a new one.
static portal_connection *held(portals_core *core, uint32_t handle) {
  size_t place = (handle & 255) - 1; // wraps for 0, and then it is no place
  return place < PORTAL_MAX_CONNECTIONS && getFromState(&getFromState(core, connections)[place], handle) == handle
           ? &getFromState(core, connections)[place]
           : NULL;
}

// The connection a frame names: `to` is my id in it, `from` is theirs.
static portal_connection *find(portals_core *core, portal_bytes to, portal_bytes from) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (getFromState(c, handle) && same(mine(c), to) && same(theirs(c), from)) return c;
  }
  return NULL;
}

// A hosted connection whose visitor has not been heard for PORTAL_QUIET_TICKS calls of portal_tick.
static portal_connection *quiet(portals_core *core) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (getFromState(c, handle) && getFromState(c, hosted) && getFromState(c, quiet) == PORTAL_QUIET_TICKS) return c;
  }
  return NULL;
}

// What is exposed under a name, or NULL.
static portal_exposed *named(portals_core *core, portal_bytes name) {
  for (size_t i = 0; i < PORTAL_MAX_EXPOSED; i++) {
    portal_exposed *exposed = &getFromState(core, exposed)[i];
    if (getFromState(exposed, name) && portal_is(name, getFromState(exposed, name))) return exposed;
  }
  return NULL;
}

// An entry of mine in the queue, as it was packed. The core keeps its length in front of it.
static portal_bytes queued(const uint8_t *at) {
  uint16_t length;
  memcpy(&length, at, sizeof length);
  return (portal_bytes){ at + sizeof length, length };
}

// What a frame of this connection spends besides its entries, when it carries `count` of them
// with this `sync`. `pack` counts it, with a writer that has no room.
static size_t around(portals_core *core, const portal_connection *c, uint32_t sync, uint32_t count) {
  portal_writer w = { NULL, 0, 0 };
  portal_piece piece = { .kind = PORTAL_PIECE_HEAD, .from = mine(c), .to = theirs(c), .sync = sync, .count = count };
  core->api->pack(&w, &piece, core);
  piece.kind = PORTAL_PIECE_FOOT;
  core->api->pack(&w, &piece, core);
  return w.length;
}

// What an entry of mine takes in a frame, after `before` others.
static size_t carried(portals_core *core, portal_bytes entry, uint32_t before) {
  portal_writer w = { NULL, 0, 0 };
  portal_piece piece = { .kind = PORTAL_PIECE_PACKED, .count = before, .body = entry };
  core->api->pack(&w, &piece, core);
  return w.length;
}

// An answer written into the core's buffer, as the body of its reply: with code 0 the value, with another code
// the text in it, which is the message. An answer that does not fit the buffer is failed, and says nothing.
static portal_bytes answer_in(const portal_writer *w, portal_code *code) {
  bool fits = w->length <= w->capacity;
  portal_reader message = portal_reader_of((portal_bytes){ w->bytes, fits ? w->length : 0 });
  if (!fits) *code = PORTAL_FAILED;
  portal_bytes body = *code ? portal_read_bytes(&message, PORTAL_TEXT) : (portal_bytes){ w->bytes, w->length };
  return body.length ? body : PORTAL_NONE;
}

// What `@describe` answers for a name I expose: { "id": name, "description": description, "actions": { action: {}, ... } },
// the actions in the order of their list. Actions that make up a type say it, and list none:
// { "id": name, "description": description, "type": type, "actions": {} }.
static void describe(const portal_exposed *exposed, portal_writer *w) {
  const portal_actions *actions = &getFromState(exposed, actions);
  const char *description = getFromState(exposed, description); // NULL: it has none, and says an empty text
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

// A place for a new connection: a free one, or failing that a hosted one that has not opened,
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
  setInState(c, quiet, 0);
  setInState(c, count, 0);
  setInState(c, length, 0);
  setInState(c, sync, 0);
  setInState(c, id_length, 0);
  setInState(c, first, hosted ? 1 + (core->api->random() & 0xFFFF) : 1); // 16 random bits
  setInState(c, next, getFromState(c, first));
  return c;
}

// Forgets a connection. `answer`: the other side gets the ended frame with `code`. The program gets
// PORTAL_CLOSE in `event` when the connection had opened or is my own visit. Without an `event` the
// program ended it itself, and is not told.
void portal_op_end(portal_connection *c, portal_event *event, portal_code code, portal_bytes message, bool answer,
                   portals_core *core) {
  if (answer) core->api->over(getFromState(c, link), mine(c), theirs(c), code, message, core);
  if (event && (getFromState(c, opened) || !getFromState(c, hosted)))
    *event = (portal_event){ PORTAL_CLOSE, ref_of(c, 0), getFromState(c, who), PORTAL_NONE, code, message };
  if (!getFromState(c, hosted)) core->api->etherUnlisten(id_of(c), getFromState(c, link), core);
  setInState(c, handle, 0);
}

// Queues an entry of mine. False: it has no room now, it can never fit a frame, or no number is left
// and the connection has ended with gone. A host may meet that at a reply, after the
// action has run.
bool portal_op_push(portal_connection *c, portal_event *event, portal_bytes method, uint32_t reply, portal_code code,
                    portal_bytes body, portals_core *core) {
  uint32_t index = getFromState(c, next);
  if (index - 1u >= PORTAL_MAX_INDEX) {
    core->api->end(c, event, PORTAL_GONE, portal_bytes_of("out of numbers"), true, core);
    return false;
  }
  portal_piece entry = { .kind = method.at ? PORTAL_PIECE_CALL : PORTAL_PIECE_REPLY, .index = index, .name = method, .reply = reply,
                         .code = code, .body = body };
  portal_writer w = { NULL, 0, 0 };
  core->api->pack(&w, &entry, core); // counted only
  size_t at = getFromState(c, length);
  uint16_t size = (uint16_t)w.length;
  if (sizeof size + w.length > sizeof getFromState(c, queue) - at) return false;
  memcpy(getFromState(c, queue) + at, &size, sizeof size);
  w = (portal_writer){ getFromState(c, queue) + at + sizeof size, size, 0 };
  core->api->pack(&w, &entry, core);
  if (around(core, c, PORTAL_MAX_INDEX, 1) + carried(core, queued(getFromState(c, queue) + at), 0) > sizeof getFromState(core, out)) return false;
  setInState(c, length, (uint16_t)(at + sizeof size + size));
  setInState(c, count, (uint16_t)(getFromState(c, count) + 1));
  setInState(c, next, index + 1);
  setInState(c, dirty, true);
  return true;
}

// Drops the entries of mine they have taken. True if any went.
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

// Sends where I stand: how far I have taken theirs, and as many of mine as fit, oldest first.
// Until `@enter` is replied to, a visitor's frame carries it alone.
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
}

// The ended frame. A message that does not fit is left out.
void portal_op_over(uint32_t link, portal_bytes from, portal_bytes to, portal_code code, portal_bytes message, portals_core *core) {
  portal_writer w = { getFromState(core, out), sizeof getFromState(core, out), 0 };
  portal_piece ended = { .kind = PORTAL_PIECE_ENDED, .from = from, .to = to, .code = code, .body = message };
  if (core->api->pack(&w, &ended, core)) core->api->etherSend(link, w.bytes, w.length, core);
  else if (message.at) core->api->over(link, from, to, code, PORTAL_NONE, core);
}

// ───────────────────────────────── frames in ─────────────────────────────────

// What a call of theirs comes to. True: the core answers it itself, and the event holds the answer
// in `code` and `body`. False: it is an action's or the program's to run. Whether a call into what I expose
// is allowed is asked first, and with no `allow` it is denied. A visitor answers `@describe` with unknown, like
// every reserved name it does not know.
bool portal_op_decide(const portal_connection *c, portal_event *call, portals_core *core) {
  portal_exposed *exposed = getFromState(c, hosted) ? named(core, getFromState(c, name)) : NULL;
  portal_writer w = { getFromState(core, out), sizeof getFromState(core, out), 0 };
  if (exposed && !(core->api->allow && core->api->allow(call, core))) call->code = PORTAL_DENIED;
  else if (portal_is(call->method, "@enter")) call->code = PORTAL_FAILED;
  else if (exposed && portal_is(call->method, "@describe")) call->code = PORTAL_OK, describe(exposed, &w);
  else if (call->method.length && call->method.at[0] == '@') call->code = PORTAL_UNKNOWN; // any other name that starts with @ is reserved, and unknown here
  else return false;
  call->body = answer_in(&w, &call->code);
  return true;
}

// The head of a connection frame. One that can be read, with a sync that is not from another connection, is heard: its connection is not quiet.
// True: its entries are wanted.
bool portal_op_start(portal_connection *c, const portal_piece *head, portal_event *event, portals_core *core) {
  uint32_t sync = head->sync;
  if (!c) { // a connection I do not know: only a frame that can be a beginning goes on, to its first entry
    if (named(core, head->to) && head->whole && !sync && head->count) return true;
    core->api->over(head->link, head->to, head->from, PORTAL_GONE, PORTAL_NONE, core);
    return false;
  }
  bool hosted = getFromState(c, hosted);
  if (hosted) setInState(c, link, head->link); // answer where their latest frame came from
  if (!head->whole || sync > PORTAL_MAX_INDEX) { // a head that cannot be read
    core->api->end(c, event, PORTAL_FAILED, PORTAL_NONE, true, core);
    return false;
  }
  // A `sync` that names no entry I sent in this connection is from another one.
  if (hosted && sync && sync - getFromState(c, first) >= getFromState(c, next) - getFromState(c, first)) {
    core->api->end(c, event, PORTAL_GONE, PORTAL_NONE, true, core);
    return false;
  }
  setInState(c, quiet, 0); // they were heard
  // They have these: stop sending them. A visitor keeps `@enter` until it is replied to.
  bool confirmed = (hosted || getFromState(c, opened)) && core->api->confirm(c, sync, core);
  // Say where I stand when they confirmed something, when their frame carries entries (they have not
  // seen my sync), when they have not confirmed all of mine, or when they have taken none of mine.
  if (confirmed || head->count || getFromState(c, count) || !sync) setInState(c, dirty, true);
  if (!hosted) return true;
  if (!sync) return false; // from sync 0 a host takes nothing
  if (getFromState(c, opened)) return true;
  setInState(c, opened, true); // the first frame that confirms one of mine
  *event = (portal_event){ PORTAL_OPEN, ref_of(c, 0), head->who, PORTAL_NONE, PORTAL_OK, PORTAL_NONE };
  return true;
}

// An entry, taken when it comes next. True: the next entry of the frame is wanted. A host takes a call
// for the program only while none of its own entries waits to be confirmed. A beginning that finds every
// place taken gets the place of a quiet connection, which ends with gone.
bool portal_op_take(portal_connection *c, const portal_piece *entry, portal_event *event, portals_core *core) {
  if (!c) {
    // The first entry of a frame that can be a beginning. An entry of a connection that ended
    // earlier in this frame is not read.
    portal_exposed *exposed = named(core, entry->to);
    if (!exposed || entry->sync) return false;
    if (entry->index != 1 || !portal_is(entry->name, "@enter")) { // only `@enter` at index 1 begins a connection
      core->api->over(entry->link, entry->to, entry->from, PORTAL_GONE, PORTAL_NONE, core);
      return false;
    }
    // A beginning. A visitor that is not let in, as none is with no `allow`, is answered, and nothing is kept.
    portal_event asked = { PORTAL_CALL, { 0, 1, portal_bytes_of(getFromState(exposed, name)) }, entry->who, entry->name, PORTAL_OK, PORTAL_NONE };
    bool allowed = core->api->allow && core->api->allow(&asked, core), fits = entry->from.length <= PORTAL_ID_SIZE;
    c = allowed && fits ? core->api->begin(asked.ref.name, true, entry->link, entry->who, core) : NULL;
    portal_connection *old = allowed && fits && !c ? quiet(core) : NULL;
    if (old) { // every place is taken: a quiet connection gives its place
      core->api->end(old, event, PORTAL_GONE, PORTAL_NONE, true, core);
      c = core->api->begin(asked.ref.name, true, entry->link, entry->who, core);
    }
    if (!c) { // not let in, no room, or an id too long to hold
      core->api->over(entry->link, entry->to, entry->from, allowed ? PORTAL_FAILED : PORTAL_DENIED, PORTAL_NONE, core);
      return false;
    }
    memcpy(getFromState(c, id), entry->from.at, entry->from.length);
    setInState(c, id_length, (uint8_t)entry->from.length);
    setInState(c, sync, 1);
    core->api->push(c, NULL, PORTAL_NONE, 1, PORTAL_OK, PORTAL_NONE, core); // the reply to `@enter`, numbered from the random first index
    return false;
  }
  if (entry->index - 1u >= PORTAL_MAX_INDEX) { // an index that cannot be read
    core->api->end(c, event, PORTAL_FAILED, PORTAL_NONE, true, core);
    return false;
  }
  // A repeat, or one that is early, is skipped by its index alone. A visitor that is
  // entering takes the reply to `@enter` whatever its index, and nothing else.
  bool call = entry->kind == PORTAL_PIECE_CALL, entering = !getFromState(c, hosted) && !getFromState(c, opened);
  if (entering ? entry->reply != 1 : entry->index != getFromState(c, sync) + 1) return true;
  // An entry that cannot be read ends the connection: the entries before it stay taken, and nothing after it is read.
  if (!entry->whole || (call ? !entry->name.length : entry->reply - 1u >= PORTAL_MAX_INDEX)) {
    core->api->end(c, event, PORTAL_FAILED, PORTAL_NONE, true, core);
    return false;
  }
  *event = (portal_event){ call ? PORTAL_CALL : PORTAL_REPLY, ref_of(c, call ? entry->index : entry->reply), getFromState(c, who),
                           entry->name, entry->code > PORTAL_TIMEOUT ? PORTAL_FAILED : (portal_code)entry->code, entry->body }; // a code above 5 is read as failed
  if (call && core->api->decide(c, event, core)) {
    // The core's own answer. While its queue has no room for it, the call is not taken: it comes
    // again, and so does the rest of the frame. An answer that can never fit is failed.
    bool answered = core->api->push(c, event, PORTAL_NONE, entry->index, event->code, event->body, core);
    if (!answered && getFromState(c, handle) && !getFromState(c, count))
      answered = core->api->push(c, event, PORTAL_NONE, entry->index, PORTAL_FAILED, PORTAL_NONE, core);
    if (!getFromState(c, handle)) return false; // no number was left: the event holds PORTAL_CLOSE
    if (answered) setInState(c, sync, entry->index);
    *event = (portal_event){ 0 };
    return answered;
  }
  // A call for an action or for the program is answered once, and that answer has to find room. So a host
  // takes the call only while none of its own entries waits to be confirmed: the answer then finds the
  // queue empty. Until then the call is not taken. It comes again, and so does the rest of the frame.
  if (call && getFromState(c, hosted) && getFromState(c, count)) {
    *event = (portal_event){ 0 };
    return false;
  }
  setInState(c, sync, entry->index);
  portal_exposed *exposed = call && getFromState(c, hosted) ? named(core, getFromState(c, name)) : NULL;
  if (exposed && getFromState(exposed, actions).count) {
    // The action runs, with the pointer its actions were exposed with, and what it gives is queued as the core's
    // own answers are: the program is told nothing of the call. A call that names no action is unknown. An answer
    // that cannot be queued, as it fits no frame or a call the action made left no room, is failed.
    const portal_actions *actions = &getFromState(exposed, actions);
    size_t at = 0;
    while (at < actions->count && !portal_is(entry->name, actions->actions[at].name)) at++;
    portal_writer w = { getFromState(core, out), sizeof getFromState(core, out), 0 };
    portal_code code = at < actions->count ? actions->actions[at].run(event, &w, getFromState(exposed, context)) : PORTAL_UNKNOWN;
    portal_bytes body = answer_in(&w, &code);
    bool answers = code != PORTAL_LATER && getFromState(c, handle) == event->ref.connection; // a call the action made may have ended it
    *event = (portal_event){ 0 };
    if (answers && !core->api->push(c, event, PORTAL_NONE, entry->index, code, body, core) && getFromState(c, handle))
      core->api->push(c, event, PORTAL_NONE, entry->index, PORTAL_FAILED, PORTAL_NONE, core);
    return getFromState(c, handle) != 0; // over: when no number was left for the answer, the event holds PORTAL_CLOSE
  }
  if (!entering) return true;
  // An error means that I am not let in, and my ended frame passes it on. A payload is not read.
  if (event->code) {
    core->api->end(c, event, event->code, event->body, true, core);
    return false;
  }
  setInState(c, opened, true);
  core->api->confirm(c, 1, core); // `@enter` is replied to: it goes
  event->type = PORTAL_OPEN;
  event->ref.index = 0;
  event->body = PORTAL_NONE;
  return true;
}

// One piece of a frame. True: the next piece of the same frame is wanted. Nothing is kept between
// two pieces: each names its connection by the frame's ids, which are ids, as the packager gives no
// piece for bytes that are not a frame.
bool portal_op_receive(const portal_piece *piece, portal_event *event, portals_core *core) {
  portal_connection *c = find(core, piece->to, piece->from);
  if (c && getFromState(c, hosted) && getFromState(c, who) != piece->who) return false; // the right ids, but the medium vouches for someone else
  if (piece->kind == PORTAL_PIECE_HEAD) return core->api->start(c, piece, event, core);
  if (piece->kind != PORTAL_PIECE_ENDED) return core->api->take(c, piece, event, core);
  // The ended frame ends the connection, and nothing answers it.
  if (c) core->api->end(c, event, piece->code - 1u < PORTAL_TIMEOUT ? (portal_code)piece->code : PORTAL_FAILED, piece->body, false, core);
  return false;
}

// ───────────────────────────────── the program's side ────────────────────────

bool portal_op_expose(const char *name, const char *description, portal_actions actions, const void *context, portals_core *core) {
  portal_bytes text = portal_bytes_of(name);
  if (!portal_is_id(text)) return false; // a name is an id in the frames
  for (size_t i = 0; i < actions.count; i++)
    if (!actions.actions[i].name || !actions.actions[i].run) return false;
  if (actions.check && !actions.check(context)) return false;
  portal_exposed *exposed = named(core, text);
  for (size_t i = 0; !exposed && i < PORTAL_MAX_EXPOSED; i++)
    if (!getFromState(&getFromState(core, exposed)[i], name)) exposed = &getFromState(core, exposed)[i];
  if (!exposed) return false;
  if (!getFromState(exposed, name)) core->api->etherListen(text, 0, core);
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

uint32_t portal_op_enter(const char *name, uint32_t link, portals_core *core) {
  portal_bytes text = portal_bytes_of(name);
  if (!portal_is_id(text)) return 0; // a name is an id in the frames
  portal_connection *c = core->api->begin(text, false, link, 0, core);
  if (!c) return 0;
  for (size_t i = 0; i < 16; i++) getFromState(c, id)[i] = "0123456789abcdef"[core->api->random() & 15]; // 64 random bits, as 16 hex digits
  setInState(c, id_length, 16);
  if (!core->api->push(c, NULL, portal_bytes_of("@enter"), 0, PORTAL_OK, PORTAL_NONE, core)) {
    setInState(c, handle, 0); // the name does not fit a frame
    return 0;
  }
  core->api->etherListen(id_of(c), link, core);
  return getFromState(c, handle);
}

// A host does not call a reserved name on its visitor. The visitor answers it only with unknown, and that
// answer waits for room behind the visitor's own calls, which the host takes only once its own call is confirmed.
uint32_t portal_op_call(uint32_t connection, const char *method, portal_bytes payload, portals_core *core) {
  portal_connection *c = held(core, connection);
  if (!c || (getFromState(c, hosted) && method[0] == '@')) return 0;
  return core->api->push(c, NULL, portal_bytes_of(method), 0, PORTAL_OK, payload, core) ? getFromState(c, next) - 1 : 0;
}

// An answer that finds no room while none of mine waits to be confirmed can never fit: failed takes its place.
bool portal_op_reply(const portal_ref *ref, portal_code code, portal_bytes body, portals_core *core) {
  portal_connection *c = held(core, ref->connection);
  if (!c) return false;
  if (core->api->push(c, NULL, PORTAL_NONE, ref->index, code, body, core)) return true;
  return getFromState(c, handle) && !getFromState(c, count) && core->api->push(c, NULL, PORTAL_NONE, ref->index, PORTAL_FAILED, PORTAL_NONE, core);
}

void portal_op_leave(uint32_t connection, portals_core *core) {
  portal_connection *c = held(core, connection);
  if (c) core->api->end(c, NULL, PORTAL_GONE, portal_bytes_of("left"), true, core);
}

void portal_op_flush(portals_core *core) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (getFromState(c, handle) && getFromState(c, dirty)) core->api->say(c, core);
  }
}

// Marks what is not confirmed, to be said again, on every connection, quiet or not. It is the
// core's only clock: a host counts the calls since each visitor's last frame, up to PORTAL_QUIET_TICKS. A
// visitor's own connection is marked with no count.
void portal_op_repeat(portals_core *core) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    portal_connection *c = &getFromState(core, connections)[i];
    if (!getFromState(c, handle)) continue;
    if (getFromState(c, hosted) && getFromState(c, quiet) < PORTAL_QUIET_TICKS) setInState(c, quiet, (uint16_t)(getFromState(c, quiet) + 1));
    if (getFromState(c, count)) setInState(c, dirty, true);
  }
}

// ───────────────────────────────── the ether's side ──────────────────────────
// A frame becomes pieces through `unpack`, and each piece goes to `receive`, until one is not wanted. A link that
// is over ends its connections through `end`, in one pass, and sends nothing.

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
