// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// An ether in C: what carries the frames of the portals core over a medium. Every ether has the same four
// functions, whatever its medium, two of which it may leave out, and the core reaches them through the three
// ether members of its table. Everything an ether hands on happens inside its `poll`, in the thread of the loop
// that calls it.
#ifndef ETHER_H
#define ETHER_H

#include "portals.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ether ether;

// An ether: it knows its medium and carries frames. Four functions, whatever the medium. `listen` and `unlisten`
// are for a medium that is shared with other ends, or that the ether lets rest while nothing is listened for. NULL:
// the ether has nothing to do there.
struct ether {
  // Frames addressed to this id are wanted from now on, on this link (0: every link). The first one starts
  // the ether.
  void (*listen)(ether *e, portal_bytes id, uint32_t link);
  // And no longer. After the last one the ether lets its medium go.
  void (*unlisten)(ether *e, portal_bytes id, uint32_t link);
  // Carries one frame out on a link. The frame is the caller's own buffer: sent, or copied, before it returns.
  void (*send)(ether *e, uint32_t link, const uint8_t *frame, size_t length);
  // Looks at the medium, waiting at most `wait_ms`, and hands on what arrived, with ether_receive and
  // ether_ended. An ether with a `listen` hands on nothing while nothing is listened for. One without hands on
  // every frame that arrives, and the core answers what it does not know with the ended frame and gone. True:
  // something arrived.
  bool (*poll)(ether *e, int32_t wait_ms);

  portals_core *core;                                            // the core it carries frames for: set by ether_plug
  void (*handle)(const portal_event *event, portals_core *core); // the program's, for what happens to the core: set by ether_on_event
};

// Plugs an ether into a core, before the core is used: the core gets its table, and the ether hands what
// arrives to this core. The core keeps the ether in its `ether`, and its `context` stays the program's own.
// False: a member of the table but `allow` is not set, and nothing is done.
bool ether_plug(ether *e, portals_core *core, const portal_api *api);

// What happens to the core, told to the program: PORTAL_OPEN, PORTAL_CLOSE, PORTAL_REPLY, and a PORTAL_CALL
// that no action answers. A program that only exposes names with actions needs none.
void ether_on_event(ether *e, void (*handle)(const portal_event *event, portals_core *core));

// One turn of a program's loop: polls the ether for at most `wait_ms`, and when nothing arrived marks what is not
// confirmed to be said again (portal_tick), then sends what waits (portal_flush). So `wait_ms` is also how long
// a silence lasts before what is not confirmed is said again.
void ether_step(ether *e, int32_t wait_ms);

// For the core's table: its three ether members, which reach the ether through the core's `ether`.
void ether_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core);
void ether_listen(portal_bytes id, uint32_t link, portals_core *core);
void ether_unlisten(portal_bytes id, uint32_t link, portals_core *core);
#define ETHER_MEMBERS .etherSend = ether_send, .etherListen = ether_listen, .etherUnlisten = ether_unlisten

// The whole table for a core on an ether, from the two functions that are the program's own:
//   static const portal_api api = ETHER_API(portal_anyone, get_rand_32);
// A function left out does not build. With NULL for `allow`, nobody gets in.
#define ETHER_API(allow_, random_) { ETHER_MEMBERS, .allow = (allow_), .random = (random_), PORTAL_CBOR, PORTAL_OPERATIONS }

// What an ether calls from its `poll`. Neither sends anything: the loop's ether_step does.

// A whole frame arrived: it goes through the core, and each event to the program's function, when it gave one.
// `who` is who the medium vouches for, or 0.
void ether_receive(ether *e, uint32_t link, uint32_t who, const uint8_t *frame, size_t length);
// A link is over: every connection the core holds on it ends with `gone` and the message `why`, nothing is
// sent for it, and each close goes to the program's function, when it gave one.
void ether_ended(ether *e, uint32_t link, const char *why);

#ifdef __cplusplus
}
#endif

#endif
