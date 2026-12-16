// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// What connects an ether to the portals core: plugging it in, the application's event callback, one iteration of
// the loop, the three ether members of the core's table, and what an ether passes on from its poll. ether.h
// describes each one.
#include "ether.h"

bool ether_plug(ether *e, portals_core *core, const portal_api *api) {
  if (!portal_complete(api)) return false;
  e->core = core;
  setInState(core, api, api);
  setInState(core, ether, e);
  return true;
}

void ether_on_event(ether *e, void (*handle)(const portal_event *event, portals_core *core)) {
  e->handle = handle;
}

void ether_step(ether *e, int32_t wait_ms) {
  if (!e->poll(e, wait_ms)) portal_tick(e->core);
  portal_flush(e->core);
}

void ether_send(uint32_t link, const uint8_t *frame, size_t length, portals_core *core) {
  ether *e = getFromState(core, ether);
  e->send(e, link, frame, length);
}

void ether_listen(portal_bytes id, uint32_t link, portals_core *core) {
  ether *e = getFromState(core, ether);
  if (e->listen) e->listen(e, id, link);
}

void ether_unlisten(portal_bytes id, uint32_t link, portals_core *core) {
  ether *e = getFromState(core, ether);
  if (e->unlisten) e->unlisten(e, id, link);
}

void ether_receive(ether *e, uint32_t link, uint32_t who, const uint8_t *frame, size_t length) {
  portal_arrival arrival = portal_arrive(link, who, frame, length);
  for (portal_event event; portal_next(e->core, &arrival, &event);)
    if (e->handle) e->handle(&event, e->core);
}

void ether_ended(ether *e, uint32_t link, const char *why) {
  portal_link_ended(e->core, link, why, e->handle);
}
