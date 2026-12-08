// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// An ether in C: it carries the frames of the portals core over a medium. Every ether has the same four
// functions, whatever its medium, two of which are optional, and the core reaches them through the three ether
// members of its table. Everything an ether passes on happens inside its `poll`, in the thread of the loop that
// calls it.
#ifndef ETHER_H
#define ETHER_H

#include "portals.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ether ether;

// An ether: it knows its medium and carries frames, with the same four functions whatever the medium. `listen`
// and `unlisten` are for a medium that is shared with other peers, or that the ether leaves idle while there is
// nothing to listen for. They are NULL if the ether has nothing to do there.
struct ether {
  // Starts listening for frames addressed to this id, on this link (0 for every link). The first call starts
  // the ether.
  void (*listen)(ether *e, portal_bytes id, uint32_t link);
  // Stops listening for frames addressed to this id on this link. After the last call the ether releases its medium.
  void (*unlisten)(ether *e, portal_bytes id, uint32_t link);
  // Sends one frame on a link. The frame is the caller's own buffer: it is sent, or copied, before this returns.
  void (*send)(ether *e, uint32_t link, const uint8_t *frame, size_t length);
  // Checks the medium, waiting at most `wait_ms`, and passes on what arrived, with ether_receive and
  // ether_ended. An ether with a `listen` passes nothing on while nothing is listened for. One without passes on
  // every frame that arrives, and the core responds to a frame it does not know with the ended frame and gone.
  // Returns true if something arrived.
  bool (*poll)(ether *e, int32_t wait_ms);

  portals_core *core;                                            // the core it carries frames for: set by ether_plug
  void (*handle)(const portal_event *event, portals_core *core); // the application's event callback: set by ether_on_event
};

// Plugs an ether into a core, before the core is used: sets the core's table, and makes the ether pass what
// arrives to this core. The core keeps the ether in its `ether` field, and its `context` stays the application's.
// Returns false, and does nothing, if any member of the table except `allow` is not set.
bool ether_plug(ether *e, portals_core *core, const portal_api *api);

// Sets the application's callback for the core's events: PORTAL_OPEN, PORTAL_CLOSE, PORTAL_REPLY, and a
// PORTAL_CALL that no action handles. An application that only exposes names with actions does not need one.
void ether_on_event(ether *e, void (*handle)(const portal_event *event, portals_core *core));

// One iteration of the application's loop: polls the ether for at most `wait_ms`, and if nothing arrived marks
// unacknowledged entries to be resent (portal_tick), then sends what is queued (portal_flush). So `wait_ms` is
// also how long a silence lasts before unacknowledged entries are resent.
void ether_step(ether *e, int32_t wait_ms);

// For the core's table: its three ether members, which reach the ether through the core's `ether` field.
void ether_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core);
void ether_listen(portal_bytes id, uint32_t link, portals_core *core);
void ether_unlisten(portal_bytes id, uint32_t link, portals_core *core);
#define ETHER_MEMBERS .etherSend = ether_send, .etherListen = ether_listen, .etherUnlisten = ether_unlisten

// The complete table for a core on an ether, from the two functions that the application provides:
//   static const portal_api api = ETHER_API(portal_anyone, get_rand_32);
// Both arguments must be given: omitting one is a compile error. With NULL for `allow`, every visitor is denied.
#define ETHER_API(allow_, random_) { ETHER_MEMBERS, .allow = (allow_), .random = (random_), PORTAL_CBOR, PORTAL_OPERATIONS }

// What an ether calls from its `poll`. Neither sends anything: the loop's ether_step does.

// A complete frame arrived: it goes through the core, and each event to the application's callback, if one is set.
// `who` is the sender's identity, as reported by the ether, or 0 if the ether identifies nobody.
void ether_receive(ether *e, uint32_t link, uint32_t who, const uint8_t *frame, size_t length);
// A link has ended: every connection the core holds on it ends with `gone` and the message `why`, nothing is
// sent for it, and each close goes to the application's callback, if one is set.
void ether_ended(ether *e, uint32_t link, const char *why);

#ifdef __cplusplus
}
#endif

#endif
