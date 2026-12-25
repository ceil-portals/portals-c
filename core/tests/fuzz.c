// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The fuzz tests of the core. fuzz.h makes the inputs, and passes them to the three readers here:
//   portal_cbor_unpack   reads an input as a frame, one piece at a time
//   portal_arrive        passes an input to a core as a frame, before a visitor enters and after it
//   sequence             runs an input as a list of steps on one core: frames that arrive, and calls of the application
//
// No test knows in advance what an input contains, so each one checks what must be true for any input. `arrives`
// compares the core before and after a frame with what the paradigm's rules require for that frame, `sends` checks each
// frame that the core sends, and `holds` checks the core's state after every step. The numbers of the rules are those of
// the paradigm's README.
#include "fuzz.h"

static bool same(portal_bytes one, portal_bytes other) {
  return one.length == other.length && (!one.length || !memcmp(one.at, other.at, one.length));
}

// ── portal_cbor_unpack ───────────────────────────────────────────────────────

// Returns whether some bytes of a piece are bytes of its frame, or none.
static bool inside(portal_bytes part, portal_bytes frame) {
  size_t at = part.at ? (size_t)(part.at - frame.at) : 0;
  return at <= frame.length && part.length <= (part.at ? frame.length - at : 0);
}

static bool unpacks(portal_bytes frame, const void *context) {
  portal_reader r = portal_reader_of(frame), before = r, start = r;
  uint32_t items = portal_read(&start, PORTAL_LIST), which = portal_read(&start, PORTAL_UINT), entries = 0;
  portal_bytes from = portal_read_bytes(&start, PORTAL_TEXT), to = portal_read_bytes(&start, PORTAL_TEXT);
  portal_piece piece = { 0 };
  size_t pieces = 0;
  (void)context;
  for (; portal_cbor_unpack(&r, &piece, NULL); pieces++, before = r) {
    must(inside(piece.from, frame) && inside(piece.to, frame) && inside(piece.name, frame) && inside(piece.body, frame),
         "a piece refers only to bytes of its frame");
    if (!pieces) {
      bool ended = which == 3, other = which != 0 && which != 3;
      must(items >= 3 && frame.at[0] <= 0x9A && piece.kind == (ended ? PORTAL_PIECE_ENDED : other ? PORTAL_PIECE_OTHER_VERSION : PORTAL_PIECE_HEAD),
           "a frame is a list of at least three items, and its length takes at most 5 bytes. It starts with 0 or 3, or with another number "
           "if it is of another version (rules 13 and 20)");
      must(portal_is_id(from) && portal_is_id(to) && same(piece.from, from) && same(piece.to, to),
           "a frame has two ids, which are its second and third items (rules 13 and 20)");
      must(piece.whole == (!other && r.at && (ended || items > 4)),
           "a head is whole if every item of it can be read, and never in a frame of another version");
      must(!other || !piece.count, "a frame of another version has no entries (rule 20)");
      entries = piece.count;
      continue;
    }
    portal_reader e = portal_reader_of(portal_read_bytes(&before, PORTAL_BYTES)); // the same entry, read one item at a time
    bool call = piece.kind == PORTAL_PIECE_CALL;
    items = portal_read(&e, PORTAL_LIST);
    portal_read(&e, PORTAL_UINT);
    if (call) portal_read_bytes(&e, PORTAL_TEXT);
    else portal_read(&e, PORTAL_UINT), portal_read(&e, PORTAL_UINT);
    if (items > (call ? 2u : 3u)) portal_read_bytes(&e, call || !piece.code ? PORTAL_BYTES : PORTAL_TEXT);
    must(pieces <= entries && pieces <= frame.length && (call || piece.kind == PORTAL_PIECE_REPLY),
         "after its head, a frame has at most as many entries as the head states and as it has bytes, and nothing else");
    must((items || !piece.index) && (items > 1 || (!call && !piece.reply)), "bytes after the last item of an entry's list are not read as items of it");
    must(piece.whole == (e.at && items > (call ? 1u : 2u)), "an entry is whole if it has an index, and a name or a reply and a code, and every item of it can be read");
  }
  must(!pieces || pieces == entries + (size_t)1 || !r.at, "every entry that the head states has a piece, up to one that the bytes do not contain in full");
  must(pieces || !start.at || items < 3 || !portal_is_id(from) || !portal_is_id(to),
       "a list of at least three items that starts with a number and two ids is a frame, whatever the number is (rules 13 and 20)");
  return pieces;
}

// ── the core, its application and its ether ──────────────────────────────────

// Two senders that differ from the others: `allow` refuses everything from the stranger, and the guest is the visitor of
// `serves`. The guest's identity is also the number of the link that joins it to the core.
enum { STRANGER = 3, GUEST = 9 };

static portals_core core, guest; // the core that is tested, and the one at the other end of the guest's link

// What the application and the ether of the core know.
static struct {
  uint32_t known[PORTAL_MAX_CONNECTIONS]; // the connection in each slot that the application knows: its own visit, or one that opened
  bool open[PORTAL_MAX_CONNECTIONS];      // whether it received PORTAL_OPEN for that connection
  uint32_t ran[PORTAL_MAX_CONNECTIONS];   // the index of the latest call that ran on it
  portal_ref later;                       // the latest call that it left for later
  uint32_t left;                          // the calls that ran and got no reply at once
  size_t listened, sent;                  // the ids that the core listens for, and the frames that it sent
  uint32_t ended_with;                    // the code of the last ended frame that it sent
  uint32_t carried[PORTAL_MAX_CONNECTIONS]; // the entries in the last frame of each slot's connection
  uint8_t mail[8][PORTAL_FRAME_SIZE];     // the frames that it sent to the guest
  size_t mail_length[8], mails;
  bool opening;                           // one of the two cores makes the id of a visit
  uint64_t drawn;                         // the random numbers that were drawn for such ids
} app;

static portal_bytes id_of(const portal_connection *c) { return (portal_bytes){ (const uint8_t *)c->id, c->id_length }; }

// Returns the connection of a core between two ids, its own and the other side's, or NULL.
static const portal_connection *between(const portals_core *of, portal_bytes own, portal_bytes other) {
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *c = &of->connections[i];
    if (c->handle && same(c->hosted ? c->name : id_of(c), own) && same(c->hosted ? id_of(c) : c->name, other)) return c;
  }
  return NULL;
}

static bool exposes(const portals_core *of, portal_bytes name) {
  for (size_t i = 0; i < PORTAL_MAX_EXPOSED; i++)
    if (of->exposed[i].name && portal_is(name, of->exposed[i].name)) return true;
  return false;
}

// Returns whether every piece of a frame can be read, and the frame has as many entries as its head states.
static bool readable(portal_bytes frame) {
  portal_reader r = portal_reader_of(frame);
  portal_piece piece = { 0 };
  if (!portal_cbor_unpack(&r, &piece, NULL) || !piece.whole) return false;
  uint32_t missing = piece.count;
  for (; portal_cbor_unpack(&r, &piece, NULL); missing--)
    if (!piece.whole) return false;
  return !missing;
}

static void sends(uint32_t link, const uint8_t *frame, size_t length, portals_core *from) {
  portal_reader r = { frame, frame + length };
  portal_piece piece = { 0 };
  must(length <= PORTAL_FRAME_SIZE && readable((portal_bytes){ frame, length }),
       "a frame that the core sends fits in PORTAL_FRAME_SIZE, and can be read in full");
  portal_cbor_unpack(&r, &piece, NULL);
  if (piece.kind == PORTAL_PIECE_HEAD) {
    const portal_connection *c = between(from, piece.from, piece.to);
    must(c && piece.sync == c->sync && (c->hosted || c->opened ? !piece.count == !c->count : piece.count == 1),
         "a frame states what the core accepted, and has entries if any wait, but only `@enter` until a visit opens (rules 2 and 7)");
    app.carried[c - from->connections] = piece.count;
    for (uint32_t index = c->next - c->count; portal_cbor_unpack(&r, &piece, NULL); index++)
      must(piece.index == index, "a frame has the oldest entries, without a gap (rule 7)");
  } else {
    app.ended_with = piece.code;
  }
  app.sent++;
  if (link != GUEST || app.mails == 8) return;
  memcpy(app.mail[app.mails], frame, length);
  app.mail_length[app.mails++] = length;
}

static void listens(portal_bytes id, uint32_t link, portals_core *from) {
  (void)id, (void)link, (void)from;
  app.listened++;
}

static void unlistens(portal_bytes id, uint32_t link, portals_core *from) {
  (void)id, (void)link, (void)from;
  app.listened--;
}

static bool allows(const portal_event *call, portals_core *from) {
  (void)from;
  return call->who != STRANGER && !portal_is(call->method, "b");
}

// A host counts from 40961, like the host of the paradigm's test cases, so that their frames continue its connections.
// The id of a visit is its number in hex, so that no two visits have the same id.
static uint32_t random32(void) {
  if (!app.opening) return 40960;
  uint64_t at = app.drawn++;
  return (uint32_t)(at / 16 >> at % 16 * 4);
}

// Returns the slot of a connection. The low byte of a handle is the slot's index plus one.
static size_t slot_of(uint32_t connection) {
  must((connection & 255) - 1 < PORTAL_MAX_CONNECTIONS, "a handle contains the number of a slot");
  return (connection & 255) - 1;
}

// A call runs, as an action or in the application.
static void runs(const portal_event *call) {
  size_t slot = slot_of(call->ref.connection);
  const portal_connection *c = &core.connections[slot];
  must(app.open[slot] && app.known[slot] == call->ref.connection, "a call runs only on an open connection");
  must(!c->hosted || (allows(call, &core) && !c->count), "a host runs a call only if `allow` accepts it, and none of its own entries waits");
  must(call->ref.index > app.ran[slot], "a call runs once (rule 8)");
  app.ran[slot] = call->ref.index;
}

// A value that fits in the core's buffer, but not in a frame.
static const uint8_t large[PORTAL_FRAME_SIZE];

// The actions of "sensor". `read` returns a number, `echo` returns its payload, or fails with a message if there is none,
// `name` returns the large value, `a` is left for later, and `allow` refuses `b`.
static portal_code acts(const portal_event *call, portal_writer *answer, const void *context) {
  static const uint8_t celsius[] = { 21 };
  (void)context;
  runs(call);
  if (portal_is(call->method, "a")) {
    app.later = call->ref, app.left++;
    return PORTAL_LATER;
  }
  if (portal_is(call->method, "read")) portal_write_packed(answer, (portal_bytes){ celsius, sizeof celsius });
  else if (portal_is(call->method, "name")) portal_write_packed(answer, (portal_bytes){ large, sizeof large });
  else if (call->body.at) portal_write_packed(answer, call->body);
  else portal_write_text(answer, "there is no payload");
  return portal_is(call->method, "echo") && !call->body.at ? PORTAL_FAILED : PORTAL_OK;
}

static void handles(const portal_event *event, portals_core *from) {
  size_t slot = slot_of(event->ref.connection);
  bool known = app.known[slot] == event->ref.connection;
  if (event->type == PORTAL_OPEN) {
    must(known ? !app.open[slot] : !app.known[slot], "a connection opens once");
    app.known[slot] = event->ref.connection, app.open[slot] = true, app.ran[slot] = 0;
  } else if (event->type == PORTAL_CLOSE) {
    must(known, "a connection that the application knows closes once");
    app.known[slot] = 0, app.open[slot] = false;
  } else if (event->type == PORTAL_REPLY) {
    must(known && app.open[slot], "a reply arrives only on an open connection");
  } else {
    runs(event);
    app.left += !portal_reply(from, &event->ref, portal_is(event->method, "name") ? (portal_bytes){ large, sizeof large } : event->body);
  }
}

static const portal_api api = { .etherSend = sends, .etherListen = listens, .etherUnlisten = unlistens, .allow = allows,
                                .random = random32, PORTAL_CBOR, PORTAL_OPERATIONS };

// What the core exposes. The calls into "sensor" run its actions, and those into "~" run in the application. The
// description of "sensor" is so long that the reply to `@describe` fits in the core's buffer, but not in a frame. A name
// that is already exposed is passed with something else to expose, which must change nothing.
static const char *const names[] = { "sensor", "~" };
static void expose(size_t name) {
  static const portal_action actions[] = { { "read", acts }, { "echo", acts }, { "name", acts }, { "a", acts }, { "b", acts } };
  static char long_text[PORTAL_FRAME_SIZE - 63];
  static portals_core before;
  memset(long_text, 'x', sizeof long_text - 1);
  memcpy(&before, &core, sizeof core);
  if (exposes(&core, portal_bytes_of(names[name])))
    must(!portal_expose(&core, names[name], "something else", PORTAL_ACTIONS(actions), actions) && !memcmp(&before, &core, sizeof core),
         "a name that is already exposed cannot be exposed again, and nothing changes");
  else
    must(portal_expose(&core, names[name], name ? "a sensor" : long_text, name ? PORTAL_NO_ACTIONS : PORTAL_ACTIONS(actions), NULL),
         "a name can be exposed if a slot is free");
}

// The application enters one of the two names at another core. It leaves one slot or more to visitors.
static void visit(size_t name, uint32_t link) {
  size_t visits = 0;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) visits += core.connections[i].handle && !core.connections[i].hosted;
  app.opening = true;
  uint32_t connection = visits + 1 < PORTAL_MAX_CONNECTIONS ? portal_open(&core, names[name], link) : 0;
  app.opening = false;
  if (connection) app.known[slot_of(connection)] = connection;
}

// Sends what is due, and compares each connection before and after.
static void flush(void) {
  static portals_core before;
  size_t sent = app.sent;
  memcpy(&before, &core, sizeof core);
  portal_flush(&core);
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *was = &before.connections[i], *is = &core.connections[i];
    if (!was->handle || !was->dirty) {
      must(!memcmp(was, is, sizeof *is), "a flush does not change a connection for which no frame is due");
      continue;
    }
    sent++;
    must(!is->dirty && is->more == (app.carried[i] < (was->hosted || was->opened ? was->count : 1u)),
         "after its frame, nothing is due for a connection, and it keeps whether entries did not fit");
  }
  must(app.sent == sent, "portal_flush sends one frame for each connection for which one is due");
}

// Compares each connection before and after a tick.
static void tick(void) {
  static portals_core before;
  memcpy(&before, &core, sizeof core);
  portal_tick(&core);
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *was = &before.connections[i], *is = &core.connections[i];
    must(!was->handle || is->dirty == (was->dirty || was->count), "portal_tick makes a frame due if entries wait to be acknowledged (rule 18)");
  }
}

static void starts(void) {
  memset(&core, 0, sizeof core), memset(&app, 0, sizeof app);
  core.api = &api;
  expose(0), expose(1);
}

// ── after every step ─────────────────────────────────────────────────────────

static void holds(void) {
  size_t listening = 0;
  for (size_t i = 0; i < PORTAL_MAX_EXPOSED; i++) listening += core.exposed[i].name != NULL;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *c = &core.connections[i];
    must(app.open[i] == (c->handle && c->opened) && app.known[i] == (c->opened || !c->hosted ? c->handle : 0),
         "the application knows its own visits and the connections that are open, and no other");
    if (!c->handle) continue;
    listening += !c->hosted;
    must(slot_of(c->handle) == i && c->quiet <= PORTAL_QUIET_TICKS && c->id_length <= PORTAL_ID_SIZE && portal_is_id(id_of(c)) &&
           c->count <= c->next - c->first && c->length <= sizeof c->queue,
         "the numbers of a connection stay within their limits");
    must(!c->hosted || (exposes(&core, c->name) && c->who != STRANGER), "a visitor is in a name that is exposed, and `allow` accepted it");
    must(!c->running, "no action runs between two steps");
    size_t at = 0;
    for (uint32_t index = c->next - c->count; index != c->next; index++) { // each entry has its length in front of it
      uint16_t size = 0;
      if (at + sizeof size <= c->length) memcpy(&size, c->queue + at, sizeof size);
      at += sizeof size;
      must(size && at + size <= c->length, "the queue contains whole entries");
      portal_reader entry = { c->queue + at, c->queue + at + size };
      portal_read(&entry, PORTAL_LIST);
      must(portal_read(&entry, PORTAL_UINT) == index, "the queue contains the entries that are not acknowledged, oldest first (rule 7)");
      at += size;
    }
    must(at == c->length, "the queue contains nothing but its entries");
  }
  must(app.listened == listening, "the core listens for the names that it exposes and for its own visits, and for nothing else");
}

// ── a frame arrives ──────────────────────────────────────────────────────────

// Passes a frame to the core, and compares the core before and after it with what the rules require. On link 2, the core can
// send only in the response to a frame.
static void arrives(portal_bytes frame, uint32_t link, uint32_t who) {
  static portals_core before;
  uint8_t *copy = copy_of(frame);
  size_t sent = app.sent, events = 0, begun = 0, room = 0;
  uint32_t left = app.left;
  memcpy(&before, &core, sizeof core);
  portal_arrival arrival = portal_arrive(link, who, copy, frame.length);
  arrival.piece.only_responds = link == 2;
  for (portal_event event; portal_next(&core, &arrival, &event); events++) handles(&event, &core);

  portal_reader r = portal_reader_of((portal_bytes){ copy, frame.length });
  portal_piece head = { 0 }, entry;
  bool read = portal_cbor_unpack(&r, &head, NULL);
  const portal_connection *was = read ? between(&before, head.to, head.from) : NULL;      // the frame's connection, before it
  const portal_connection *is = was ? &core.connections[was - before.connections] : NULL; // the same slot, after it
  if (!read || (was && (was->hosted || was->opened) && was->who != who)) {
    must(!events && app.sent == sent && !memcmp(&before, &core, sizeof core),
         read ? "a frame from another sender changes nothing, and gets no response (rule 19)"
              : "bytes that are not a frame change nothing, and get no response (rule 13)");
    free(copy - 1);
    return;
  }

  // Whether the frame is of this connection: its `sync` is the index of an entry that the core sent in it, which is only
  // `@enter` until a visit opens, or 0 from a visitor.
  bool of_it = was && head.whole && ((was->hosted && !head.sync) ||
                                     head.sync - was->first < (was->hosted || was->opened ? was->next - was->first : 1u));

  // The entries that the core may accept: `next` to `last`, one after another, and the calls among those it accepted. A
  // visit that has not opened accepts the reply to `@enter`, whatever its index, and continues from there. A host
  // accepts nothing from sync 0.
  bool entering = was && !was->hosted && !was->opened, begins = false, breaks = false;
  uint32_t next = was ? was->sync + 1 : 1, last = next - 1, calls = 0;
  entry = head;
  for (uint32_t i = 0; head.kind == PORTAL_PIECE_HEAD && !breaks && portal_cbor_unpack(&r, &entry, NULL); i++) {
    bool call = entry.kind == PORTAL_PIECE_CALL, due = entering ? entry.reply == 1 : entry.index == last + 1;
    if (!i) begins = !was && head.whole && !head.sync && entry.index == 1 && portal_is(entry.name, "@enter") && exposes(&before, head.to);
    if (!was || (was->hosted && !head.sync)) continue;
    breaks = !entry.index || (due && (!entry.whole || !(call ? entry.name.length : entry.reply) || (entering && entry.code)));
    if (breaks || !due) continue;
    if (entering) next = entry.index;
    last = entry.index, entering = false, calls += call && is->sync >= last;
  }

  // Every other connection stays as it is, except for one that gives up its slot to the connection that begins.
  begins = begins && who != STRANGER && head.from.length <= PORTAL_ID_SIZE;
  for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
    const portal_connection *one = &before.connections[i], *now = &core.connections[i];
    bool other = now->handle && now->handle != one->handle;
    room += !one->handle || (one->hosted && (!one->opened || one->quiet == PORTAL_QUIET_TICKS));
    begun += other && now->hosted && !now->quiet;
    must(other || now == is || !memcmp(one, now, sizeof *one), "a frame changes no other connection");
    must(!other || !now->more, "a connection begins with nothing left of the one that had its slot");
  }
  must(begun == (begins && room),
       "a connection begins with the first frame of a visitor that is accepted, if it can have a slot, and with nothing else (rule 3)");

  bool goes_on = is && is->handle == was->handle;
  if (head.kind == PORTAL_PIECE_ENDED) {
    must(app.sent == sent && !goes_on, "the ended frame ends its connection, and gets no response (rule 10)");
  } else if (head.kind == PORTAL_PIECE_OTHER_VERSION) {
    must(!goes_on && events == (was && (was->opened || !was->hosted)),
         "a frame of another version ends its connection, and causes no other event (rule 20)");
    must(app.sent == sent + (was || exposes(&before, head.to)) && (app.sent == sent || app.ended_with == PORTAL_FAILED),
         "a frame of another version gets the ended frame with failed if the core knows its connection or exposes the name that it is addressed "
         "to, and no response in any other case (rule 20)");
  } else if (!was) {
    must(begun || app.sent == sent + 1, "a frame of a connection that the core does not know gets the ended frame (rules 3 and 11)");
  } else if (goes_on) {
    must(of_it, "a head that cannot be read, or a sync of another connection, ends the connection (rules 5 and 15)");
    must(is->who == (!was->hosted && !was->opened && is->opened ? who : was->who), "a visitor remembers who sent the reply to `@enter` (rule 19)");
    must(is->sync == was->sync || is->sync - next < last + 1 - next, "the core accepts an entry only if it is the next one (rule 8)");
    must(!breaks || is->sync != last, "an entry that cannot be read ends the connection, and so does an error in the reply to `@enter` (rules 4 and 15)");
    must(is->next - was->next == calls - (app.left - left), "each call that the core accepts gets one reply (rule 17)");
    uint32_t oldest = was->next - was->count, acknowledged = was->hosted || was->opened ? head.sync : is->opened;
    if (acknowledged >= oldest) oldest = acknowledged < was->next ? acknowledged + 1 : was->next;
    must(is->next - is->count == oldest, "an entry leaves the queue when it is acknowledged, and not before (rule 18)");
    must(!is->quiet, "the connection of a frame is not quiet");
    // When a frame is due (rule 18). `waits`: entries that the core had queued before the frame are still not acknowledged.
    bool waits = oldest != was->next, confirmed = oldest != was->next - was->count;
    bool accepted = is->sync != was->sync, queued = is->next != was->next;
    must(is->dirty == (was->dirty || accepted || queued || (was->hosted && !head.sync) || (waits ? link == 2 : head.count != 0) || (was->more && confirmed)),
         "a frame that arrives makes one due only if the core accepts an entry of it or queues one, if it has entries and none of the "
         "core's own waits, if one waits and the core can only respond, if a host gets sync 0, or if it acknowledges entries and others "
         "did not fit in the last frame");
  } else {
    must(app.sent == sent + 1 && (of_it || events == (was->opened || !was->hosted)),
         "a connection that a frame ends gets the ended frame, and nothing of a frame of another connection is accepted (rules 5 and 15)");
  }
  free(copy - 1);
}

// ── a visitor ────────────────────────────────────────────────────────────────

static void guest_sends(uint32_t link, const uint8_t *frame, size_t length, portals_core *from) {
  (void)link, (void)from;
  arrives((portal_bytes){ frame, length }, GUEST, GUEST);
}

static const portal_api guest_api = { .etherSend = guest_sends, .etherListen = portal_unshared, .etherUnlisten = portal_unshared,
                                      .allow = portal_anyone, .random = random32, PORTAL_CBOR, PORTAL_OPERATIONS };

// The guest enters "sensor" and calls `read`. It is also the host of what the core has entered on its link. `id` is the
// id of its visit, or NULL for one that its core makes. Returns whether its call got the reply.
static bool serves(const char *id) {
  bool replied = false;
  memset(&guest, 0, sizeof guest);
  guest.api = &guest_api;
  portal_expose(&guest, "sensor", NULL, PORTAL_NO_ACTIONS, NULL);
  app.opening = true;
  uint32_t visit = portal_open(&guest, "sensor", GUEST), call = portal_call(&guest, visit, "read", PORTAL_NONE);
  app.opening = false;
  if (id) memcpy(guest.connections[0].id, id, guest.connections[0].id_length = (uint8_t)strlen(id));
  else if (between(&core, portal_bytes_of("sensor"), id_of(&guest.connections[0]))) return serves(NULL); // a visitor has this id: the next one
  for (int round = 0; round < 3; round++) {
    app.mails = 0;
    portal_flush(&guest);
    flush();
    for (size_t i = 0; i < app.mails; i++) {
      portal_arrival arrival = portal_arrive(GUEST, 0, app.mail[i], app.mail_length[i]);
      for (portal_event event; portal_next(&guest, &arrival, &event);)
        replied = replied || (event.type == PORTAL_REPLY && event.ref.index == call && event.code == PORTAL_OK);
    }
  }
  return replied;
}

// ── portal_arrive ────────────────────────────────────────────────────────────

// The core has entered "sensor" at the guest, and the guest enters "sensor" at the core. Both visits have the id of the
// visitor in the paradigm's test cases, if it can be stored, so that their frames belong to one of the two connections.
static bool one_frame(portal_bytes frame, const void *context) {
  static const char visitor[] = "3a1aa6e2-3fe5-4021-952a-98d812f8c338";
  const char *id = sizeof visitor - 1 > PORTAL_ID_SIZE ? NULL : visitor;
  (void)context;
  starts();
  visit(0, GUEST);
  if (id) memcpy(core.connections[0].id, id, core.connections[0].id_length = sizeof visitor - 1);
  arrives(frame, GUEST, GUEST);
  holds();
  must(serves(id), "a visitor enters and gets its reply, whatever arrived before");
  holds();
  arrives(frame, GUEST, GUEST);
  flush();
  holds();
  return readable(frame);
}

// ── sequence ─────────────────────────────────────────────────────────────────

// What a step does: the low half of its first byte. The high half is its argument, which selects a connection, a name or
// a link. After the first byte of a frame come a place in it, a change at that place, its length, and the frame. FRAME
// passes it on as it is, and the steps after FRAME write it again as the next frame of the connection: from another
// sender, twice, with sync 0, with a sync that acknowledges nothing new, with one that acknowledges everything, or with
// one that acknowledges only the oldest entry. In CALL, the argument selects the size of the payload, and whether the
// step fills the queue with calls and sends as many as fit in a frame.
enum { TICK, FLUSH, OPEN, CLOSE, EXPOSE, UNEXPOSE, CALL, REPLY, END_LINK, FRAME, FROM_ANOTHER, TWICE, SYNC_0, NOTHING_NEW, NEXT, OLDEST };

// Writes the frame that begins a connection.
static portal_bytes first_frame(const char *id, const char *name, portal_writer w) {
  uint8_t room[16];
  portal_writer entry = PORTAL_WRITER(room);
  portal_piece head = { .kind = PORTAL_PIECE_HEAD, .from = portal_bytes_of(id), .to = portal_bytes_of(name), .count = 1 };
  portal_piece enter = { .kind = PORTAL_PIECE_CALL, .index = 1, .name = portal_bytes_of("@enter") };
  portal_cbor_pack(&entry, &enter, NULL);
  portal_cbor_pack(&w, &head, NULL);
  portal_write_bytes(&w, PORTAL_BYTES, portal_written(&entry));
  return portal_written(&w);
}

// Writes a frame again as the next one from the other side of a connection: with the ids of the connection, this sync and
// the next indexes. A visit that has not opened gets the reply to `@enter`, and an error in it has a message that is too
// long for the ended frame. A frame that cannot be read in full is returned as it is.
static portal_bytes next_frame(const portal_connection *c, portal_bytes frame, uint32_t sync, portal_writer w) {
  portal_reader r = portal_reader_of(frame);
  portal_piece piece = { 0 };
  if (!readable(frame)) return frame;
  portal_cbor_unpack(&r, &piece, NULL);
  piece.from = c->hosted ? id_of(c) : c->name, piece.to = c->hosted ? c->name : id_of(c), piece.sync = sync;
  portal_cbor_pack(&w, &piece, NULL);
  for (uint32_t index = c->sync + 1; portal_cbor_unpack(&r, &piece, NULL); index++) {
    uint8_t room[256 + sizeof large];
    portal_writer entry = PORTAL_WRITER(room);
    piece.index = index;
    if (piece.reply && !c->opened) {
      piece.reply = 1;
      if (piece.code) piece.body = (portal_bytes){ large, sizeof large };
    }
    portal_cbor_pack(&entry, &piece, NULL);
    portal_write_bytes(&w, PORTAL_BYTES, portal_written(&entry));
  }
  return portal_written(&w);
}

static bool runs_steps(portal_bytes steps, const void *context) {
  static const uint8_t payload[128];
  static portals_core before;
  bool opened = false;
  (void)context;
  starts();
  for (size_t at = 0; at < steps.length;) {
    uint8_t step = steps.at[at] & 15, argument = steps.at[at] >> 4;
    size_t name = argument % 2, held = 0;
    uint32_t link = 1 + argument % 2u, who = argument % 4u;
    portal_connection none = { 0 }, *c = &none; // a connection that the core holds, or none
    for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) held += core.connections[i].handle != 0;
    held = argument % (held + 1);
    for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++)
      if (core.connections[i].handle && !held--) c = &core.connections[i];
    at++;
    if (step == TICK) tick();
    if (step == FLUSH) flush();
    if (step == OPEN) visit(name, link);
    if (step == EXPOSE) expose(name);
    if (step == CALL) {
      bool fills = argument % 4 == 3;
      while (portal_call(&core, c->handle, "name", (portal_bytes){ payload, argument * 8u }) && fills) continue;
      if (fills) flush();
    }
    if (step == REPLY) portal_reply(&core, &app.later, PORTAL_NONE);
    if (step == CLOSE || step == UNEXPOSE || step == END_LINK) {
      memcpy(&before, &core, sizeof core);
      if (step == CLOSE) portal_close(&core, c->handle);
      if (step == UNEXPOSE) portal_unexpose(&core, names[name]);
      if (step == END_LINK) portal_link_ended(&core, link, "closed", handles);
      for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) {
        const portal_connection *one = &before.connections[i], *now = &core.connections[i];
        bool ends = step == CLOSE ? now == c : step == UNEXPOSE ? one->hosted && portal_is(one->name, names[name]) : one->link == link;
        must(now->handle == (ends ? 0 : one->handle), "the connections that the application or a link ends are over, and no other");
        if (ends && step != END_LINK) app.known[i] = 0, app.open[i] = false; // the application gets no event for what it ends itself
      }
    }
    if (step >= FRAME) {
      uint8_t head[3] = { 0 }, room[512 + sizeof large]; // the place, the change and the length
      char id[] = "visitor-a";
      for (size_t i = 0; i < 3 && at < steps.length; i++) head[i] = steps.at[at++];
      portal_bytes frame = { steps.at + at, head[2] < steps.length - at ? head[2] : steps.length - at };
      uint32_t oldest = c->next - c->count, sync = c->next - 1;
      if (step == SYNC_0) sync = 0;
      if (step == NOTHING_NEW) sync = oldest == c->first ? oldest : oldest - 1;
      if (step == OLDEST && c->count) sync = oldest;
      at += frame.length;
      id[8] = (char)(id[8] + argument);
      if (step != FRAME && c->handle) frame = next_frame(c, frame, sync, PORTAL_WRITER(room));
      if (step != FRAME && !c->handle) frame = first_frame(id, names[name], PORTAL_WRITER(room));
      if (step != FRAME && (c->hosted || c->opened)) who = step == FROM_ANOTHER ? c->who + 1 : c->who;
      if (frame.at == room && head[0]) { // one byte is changed, or the frame is cut there
        size_t place = head[0] % frame.length;
        room[place] = (uint8_t)(room[place] + head[1]);
        if (!head[1]) frame.length = place;
      }
      for (int copies = step == TWICE ? 2 : 1; copies; copies--) arrives(frame, link, who);
    }
    holds();
    for (size_t i = 0; i < PORTAL_MAX_CONNECTIONS; i++) opened |= app.open[i];
  }
  expose(0);
  for (int i = 0; i < PORTAL_QUIET_TICKS; i++) portal_tick(&core);
  must(serves(NULL), "a visitor enters and gets its reply once the other visitors are quiet");
  holds();
  return opened;
}

// Writes a sequence of 2 to 8 frames, with up to two other steps before each. Three frames in four are a test case that
// can be read, and the others a mutated one. One frame in four is changed after it was written for its connection: it is
// cut, or one byte is one more, one less or another. For one in eight of these, that byte is the first item of the frame,
// so that open connections get frames of another version too.
static size_t sequence(uint8_t *into, size_t size) {
  static const uint8_t others[] = { TICK, TICK, FLUSH, FLUSH, FLUSH, OPEN, OPEN, CLOSE, EXPOSE, UNEXPOSE, CALL, CALL, CALL, REPLY, REPLY, END_LINK };
  size_t length = 0;
  must(size >= 8 * (2 + 4 + 255), "the longest sequence fits");
  for (uint64_t frames_left = 2 + random64() % 7; frames_left; frames_left--) {
    for (uint64_t count = random64() % 3; count; count--) {
      uint64_t both = random64();
      into[length++] = (uint8_t)((both & 15) << 4 | others[both >> 4 & 15]);
    }
    uint64_t dice = random64();
    uint8_t *step = into + length;
    portal_bytes frame = { step + 4, mutated(step + 4, 255) };
    for (int tries = 0; dice % 4 && tries < 8; tries++) {
      frame = cases[random64() % case_count];
      if (readable(frame)) break;
    }
    step[0] = (uint8_t)((dice >> 8 & 15) << 4 | (FRAME + (dice >> 16) % (16 - FRAME)));
    step[1] = (uint8_t)(dice >> 24 & 3 ? 0 : dice >> 56 & 7 ? dice >> 32 : 1);
    step[2] = (const uint8_t[]){ 0, 1, 255, (uint8_t)(dice >> 48) }[dice >> 40 & 3];
    step[3] = (uint8_t)frame.length;
    memmove(step + 4, frame.at, frame.length);
    length += 4 + frame.length;
  }
  return length;
}

const reader readers[] = {
  { "portal_cbor_unpack", unpacks, NULL, NULL, NULL },
  { "portal_arrive", one_frame, NULL, NULL, NULL },
  { "sequence", runs_steps, NULL, NULL, sequence },
  { NULL, NULL, NULL, NULL, NULL },
};
