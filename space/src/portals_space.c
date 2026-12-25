// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// Spaces: the five functions declared in portals_space.h, which serve the application's properties, the check that
// every property can be served, the changes and their notifications, and the five as the actions the core runs. A
// path, a value and a payload come from the visitor: they are read only with the core's reader, and a name is only
// compared, in full, with the keys.
#include "portals_space.h"

static const char *const types[] = { "number", "string", "boolean", "function", "object" }; // by a property's `type`

// A value can be set if its property has `.writable` and somewhere to store the value: `.set`, or `.at`.
static bool settable(const portal_space_property *at) {
  uint8_t type = at->any.type;
  return type == PORTAL_SPACE_TYPE_NUMBER    ? at->number.writable && (at->number.set || at->number.at)
         : type == PORTAL_SPACE_TYPE_BOOLEAN ? at->boolean.writable && (at->boolean.set || at->boolean.at)
                                             : type == PORTAL_SPACE_TYPE_STRING && at->string.writable && (at->string.set || at->string.at);
}

// Writes a value of `type`.
static void write_value(uint8_t type, const portal_space_value *v, portal_writer *w) {
  if (type == PORTAL_SPACE_TYPE_NUMBER) portal_write_int(w, v->number);
  if (type == PORTAL_SPACE_TYPE_STRING)
    portal_write_bytes(w, PORTAL_TEXT, v->length ? (portal_bytes){ (const uint8_t *)v->string, v->length } : portal_bytes_of(v->string ? v->string : ""));
  if (type == PORTAL_SPACE_TYPE_BOOLEAN) portal_write_bool(w, v->boolean);
}

// Reads one value of `type`. Returns false if the next item is not a value of that type, or is a number
// outside int32_t. A string is not copied, and the empty string is "", so that a string of length 0 is a C string.
static bool read_value(uint8_t type, portal_reader *r, portal_space_value *v) {
  if (type == PORTAL_SPACE_TYPE_STRING) {
    portal_bytes text = portal_read_bytes(r, PORTAL_TEXT);
    v->string = text.length ? (const char *)text.at : "";
    v->length = text.length;
    return r->at != NULL;
  }
  if (type == PORTAL_SPACE_TYPE_BOOLEAN) {
    v->boolean = portal_read_bool(r);
    return r->at != NULL;
  }
  v->number = portal_read_int(r);
  return type == PORTAL_SPACE_TYPE_NUMBER && r->at != NULL;
}

// Returns the property named `name` of the object `at`, or NULL if there is none or `at` is not an object.
static const portal_space_property *property_named(const portal_space_property *at, portal_bytes name) {
  for (size_t i = 0; at->any.type == PORTAL_SPACE_TYPE_OBJECT && i < at->object.count; i++)
    if (portal_is(name, at->object.children[i]->any.key)) return at->object.children[i];
  return NULL;
}

// Returns true if `fill` can fill a function's input from a payload: it is one value, or an object of at most
// PORTAL_SPACE_MAX_INPUTS values. A function or an object is not a value.
static bool fillable(const portal_space_property *input) {
  bool object = input->any.type == PORTAL_SPACE_TYPE_OBJECT;
  size_t count = object ? input->object.count : 1, values = 0;
  for (size_t i = 0; i < count; i++) {
    uint8_t type = (object ? input->object.children[i] : input)->any.type;
    values += type != PORTAL_SPACE_TYPE_FUNCTION && type != PORTAL_SPACE_TYPE_OBJECT;
  }
  return values == count && count <= PORTAL_SPACE_MAX_INPUTS;
}

// Returns true if every property of the object `at` can be served: it has a key, a function has a `.call` and an
// input that can be filled, a property with `.writable` has somewhere to store the value, and a string with `.at` has
// a `.size`. The same must be true for the properties below it, and for those of a function's input and output.
static bool all_valid(const portal_space_property *at) {
  for (size_t i = 0; at->any.type == PORTAL_SPACE_TYPE_OBJECT && i < at->object.count; i++) {
    const portal_space_property *property = at->object.children[i];
    uint8_t type = property->any.type;
    bool function = type == PORTAL_SPACE_TYPE_FUNCTION;
    bool writable = type == PORTAL_SPACE_TYPE_NUMBER    ? property->number.writable
                    : type == PORTAL_SPACE_TYPE_BOOLEAN ? property->boolean.writable
                                                        : type == PORTAL_SPACE_TYPE_STRING && property->string.writable;
    bool unsized = type == PORTAL_SPACE_TYPE_STRING && property->string.at && !property->string.size;
    if (!property->any.key || (writable && !settable(property)) || (function && !property->function.call) || unsized || !all_valid(property)) return false;
    if (function && property->function.input && !(fillable(property->function.input) && all_valid(property->function.input))) return false;
    if (function && property->function.output && !all_valid(property->function.output)) return false;
  }
  return true;
}

// Returns the property at `path`, or NULL if there is none or `path` is not a list of strings with nothing after it.
static const portal_space_property *find_property(const portal_space *space, portal_bytes path) {
  const portal_space_property *at = space->root;
  portal_reader r = portal_reader_of(path);
  for (uint32_t names = portal_read(&r, PORTAL_LIST); at && r.at && names; names--) at = property_named(at, portal_read_bytes(&r, PORTAL_TEXT));
  return r.at && r.at == r.end ? at : NULL;
}

// Writes what `get` returns for a property: its value, or for an object a map of its properties' values by name,
// recursively. A function has no value, so the map omits it. A value is what the property's `.get` returns, else what
// is at its `.at`, else its `.value`.
static void write_property_value(const portal_space_property *at, portal_writer *w) {
  uint8_t type = at->any.type;
  portal_space_value v = { .number = 0 };
  if (type == PORTAL_SPACE_TYPE_NUMBER) v.number = at->number.get ? at->number.get() : at->number.at ? *at->number.at : at->number.value;
  if (type == PORTAL_SPACE_TYPE_BOOLEAN) v.boolean = at->boolean.get ? at->boolean.get() : at->boolean.at ? *at->boolean.at : at->boolean.value;
  if (type == PORTAL_SPACE_TYPE_STRING) v.string = at->string.get ? at->string.get() : at->string.at ? at->string.at : at->string.value;
  if (type != PORTAL_SPACE_TYPE_OBJECT) {
    write_value(type, &v, w);
    return;
  }
  uint32_t values = 0;
  for (size_t i = 0; i < at->object.count; i++) values += at->object.children[i]->any.type != PORTAL_SPACE_TYPE_FUNCTION;
  portal_write(w, PORTAL_MAP, values);
  for (size_t i = 0; i < at->object.count; i++)
    if (at->object.children[i]->any.type != PORTAL_SPACE_TYPE_FUNCTION) {
      portal_write_text(w, at->object.children[i]->any.key);
      write_property_value(at->object.children[i], w);
    }
}

// Writes a node of the schema: `key` in a list of children, `type`, `meta` if there is anything to put in it,
// then `children` for an object. A node under `input` or `output` describes a value that is passed: it has
// its type, description, unit and children.
static void node(const portal_space_property *at, const char *key, bool passed, portal_writer *w) {
  uint8_t type = at->any.type;
  bool function = type == PORTAL_SPACE_TYPE_FUNCTION && !passed, writable = !passed && settable(at);
  const char *unit = type == PORTAL_SPACE_TYPE_NUMBER ? at->number.unit : type == PORTAL_SPACE_TYPE_STRING ? at->string.unit : NULL;
  const char *const strings[][2] = { { "key", key }, { "type", types[type] }, { "description", at->any.description }, { "unit", unit } };
  const portal_space_property *const inout[] = { function ? at->function.input : NULL, function ? at->function.output : NULL };
  uint32_t meta = (uint32_t)((strings[2][1] != NULL) + (strings[3][1] != NULL) + writable + (inout[0] != NULL) + (inout[1] != NULL));
  portal_write(w, PORTAL_MAP, (uint32_t)(key != NULL) + 1 + (meta > 0) + (type == PORTAL_SPACE_TYPE_OBJECT));
  for (size_t i = 0; i < 4; i++) {
    if (i == 2 && meta) { // the entries after the type go under `meta`
      portal_write_text(w, "meta");
      portal_write(w, PORTAL_MAP, meta);
    }
    if (strings[i][1]) {
      portal_write_text(w, strings[i][0]);
      portal_write_text(w, strings[i][1]);
    }
  }
  if (writable) {
    portal_write_text(w, "writable");
    portal_write_bool(w, true);
  }
  for (size_t i = 0; i < 2; i++)
    if (inout[i]) {
      portal_write_text(w, i ? "output" : "input");
      node(inout[i], NULL, true, w);
    }
  if (type != PORTAL_SPACE_TYPE_OBJECT) return;
  portal_write_text(w, "children");
  portal_write(w, PORTAL_LIST, (uint32_t)at->object.count);
  for (size_t i = 0; i < at->object.count; i++) node(at->object.children[i], at->object.children[i]->any.key, passed, w);
}

// Fills a function's input values from a payload, as its `input` describes. Returns false if the payload does
// not match.
static bool fill(const portal_space_property *input, portal_bytes payload, portal_space_value *inputs) {
  portal_reader r = portal_reader_of(payload);
  bool seen[PORTAL_SPACE_MAX_INPUTS] = { false };
  if (input->any.type != PORTAL_SPACE_TYPE_OBJECT) return read_value(input->any.type, &r, inputs) && r.at == r.end;
  uint32_t pairs = portal_read(&r, PORTAL_MAP);
  if (pairs != input->object.count || pairs > PORTAL_SPACE_MAX_INPUTS) return false;
  for (uint32_t i = 0; i < pairs && r.at; i++) {
    portal_bytes name = portal_read_bytes(&r, PORTAL_TEXT);
    size_t child = 0;
    while (child < pairs && !portal_is(name, input->object.children[child]->any.key)) child++;
    if (child == pairs || seen[child] || !read_value(input->object.children[child]->any.type, &r, &inputs[child])) return false;
    seen[child] = true;
  }
  return r.at && r.at == r.end;
}

// Returns how many levels below `at` the property `property` is: 0 if it is `at`, or -1 if it is not there. Only an
// object has properties below it: a function's input and output are not properties of the space.
static int depth(const portal_space_property *at, const portal_space_property *property) {
  for (size_t i = 0; at != property && at->any.type == PORTAL_SPACE_TYPE_OBJECT && i < at->object.count; i++) {
    int below = depth(at->object.children[i], property);
    if (below >= 0) return below + 1;
  }
  return at == property ? 0 : -1;
}

// Records a change at `property` for every observation of it, of a property above it or of one under it. An
// observation keeps one change: a second, different one makes it a change at the observed property itself.
static void mark(const portal_space *space, const portal_space_property *property) {
  for (size_t i = 0; space->observations && i < PORTAL_SPACE_MAX_OBSERVATIONS; i++) {
    portal_space_observation *o = &space->observations->list[i];
    if (o->connection && (depth(o->property, property) >= 0 || depth(property, o->property) >= 0))
      o->changed = !o->changed || o->changed == property ? property : o->property;
  }
}

// Writes the path of `property`: the names from the space down to it.
static void write_path(const portal_space *space, const portal_space_property *property, portal_writer *w) {
  portal_write(w, PORTAL_LIST, (uint32_t)depth(space->root, property));
  for (const portal_space_property *at = space->root; at != property;) {
    size_t i = 0;
    while (depth(at->object.children[i], property) < 0) i++;
    at = at->object.children[i];
    portal_write_text(w, at->any.key);
  }
}

bool portal_space_valid(const portal_space *space) {
  return all_valid(space->root);
}

portal_code portal_space_schema(const portal_space *space, portal_writer *into) {
  node(space->root, NULL, false, into);
  return PORTAL_OK;
}

portal_code portal_space_get(const portal_space *space, portal_bytes path, portal_writer *into) {
  const portal_space_property *at = find_property(space, path);
  if (!at) return PORTAL_UNKNOWN;
  if (at->any.type == PORTAL_SPACE_TYPE_FUNCTION) return PORTAL_DENIED; // a function has no value
  write_property_value(at, into);
  return PORTAL_OK;
}

// A value that is set is passed to `.set` first, which may reject it, and then written to `.at`. A string that does
// not fit in its `.size` with its terminating zero is rejected before that. A value that is not rejected is a change.
portal_code portal_space_set(const portal_space *space, portal_bytes path, portal_bytes value) {
  const portal_space_property *at = find_property(space, path);
  portal_reader r = portal_reader_of(value);
  portal_space_value v = { .number = 0 };
  if (!at) return PORTAL_UNKNOWN;
  if (!settable(at)) return PORTAL_DENIED;
  if (!read_value(at->any.type, &r, &v) || r.at != r.end) return PORTAL_FAILED;
  bool number = at->any.type == PORTAL_SPACE_TYPE_NUMBER, boolean = at->any.type == PORTAL_SPACE_TYPE_BOOLEAN;
  bool accepted = number    ? !at->number.set || at->number.set(v.number)
                  : boolean ? !at->boolean.set || at->boolean.set(v.boolean)
                            : (!at->string.at || v.length < at->string.size) && (!at->string.set || at->string.set(v.string, v.length));
  if (accepted && number && at->number.at) *at->number.at = v.number;
  if (accepted && boolean && at->boolean.at) *at->boolean.at = v.boolean;
  if (accepted && !number && !boolean && at->string.at) {
    memcpy(at->string.at, v.string, v.length);
    at->string.at[v.length] = 0;
  }
  if (accepted) mark(space, at);
  return accepted ? PORTAL_OK : PORTAL_FAILED;
}

portal_code portal_space_call(const portal_space *space, portal_bytes path, portal_bytes payload, portal_writer *into) {
  const portal_space_property *at = find_property(space, path);
  portal_space_value inputs[PORTAL_SPACE_MAX_INPUTS] = { { .number = 0 } }, result;
  if (!at) return PORTAL_UNKNOWN;
  if (at->any.type != PORTAL_SPACE_TYPE_FUNCTION) return PORTAL_DENIED;
  if (at->function.input && !fill(at->function.input, payload, inputs))
    result = portal_space_error(.reason = "the payload does not match the expected type");
  else
    result = at->function.call(at->function.input ? inputs : NULL);
  if (result.failed && result.reason) portal_write_text(into, result.reason);
  if (result.failed) return result.code >= PORTAL_DENIED && result.code <= PORTAL_TIMEOUT ? (portal_code)result.code : PORTAL_FAILED;
  if (at->function.output) write_value(at->function.output->any.type, &result, into);
  return PORTAL_OK;
}

// An observation is found by its connection and its property, and a new one uses the first free slot.
portal_code portal_space_observe(const portal_space *space, uint32_t observer, portal_bytes path, bool stop) {
  const portal_space_property *at = space->observations ? find_property(space, path) : NULL;
  portal_space_observation *spare = NULL;
  if (!at) return PORTAL_UNKNOWN;
  if (at->any.type == PORTAL_SPACE_TYPE_FUNCTION) return PORTAL_DENIED; // a function has no value
  if (!observer) return PORTAL_FAILED;
  for (size_t i = 0; i < PORTAL_SPACE_MAX_OBSERVATIONS; i++) {
    portal_space_observation *o = &space->observations->list[i];
    if (o->connection == observer && o->property == at) {
      if (stop) *o = (portal_space_observation){ .connection = 0 };
      return PORTAL_OK;
    }
    if (!o->connection && !spare) spare = o;
  }
  if (stop) return PORTAL_OK; // it is not observed
  if (!spare) return PORTAL_FAILED;
  *spare = (portal_space_observation){ .connection = observer, .property = at };
  return PORTAL_OK;
}

bool portal_space_changed_at(const portal_space *space, const char *const *names, size_t count) {
  const portal_space_property *at = space->root;
  for (size_t i = 0; at && i < count; i++) at = property_named(at, portal_bytes_of(names[i]));
  if (!at || at->any.type == PORTAL_SPACE_TYPE_FUNCTION) return false;
  mark(space, at);
  return true;
}

// ───────────────────────────────── through the core ──────────────────────────

// Splits the body of a call, [path, value] for `set`, [path] or [path, payload] for `call`, and [path] or [path, stop]
// for `observe`, into the path and what follows it. Returns how many items the list has, or 0 if it has another form.
static uint32_t split(portal_bytes body, portal_bytes *path, portal_bytes *after) {
  portal_reader r = portal_reader_of(body);
  uint32_t items = portal_read(&r, PORTAL_LIST);
  path->at = r.at;
  for (uint32_t names = portal_read(&r, PORTAL_LIST); r.at && names; names--) portal_read_bytes(&r, PORTAL_TEXT);
  path->length = r.at ? (size_t)(r.at - path->at) : 0;
  *after = (portal_bytes){ r.at, r.at ? (size_t)(r.end - r.at) : 0 };
  return r.at && items == (after->length ? 2u : 1u) ? items : 0;
}

// The five actions as the core runs them, each calling the function above of the same name.
static portal_code run_schema(const portal_event *call, portal_writer *into, const void *space) {
  (void)call;
  return portal_space_schema(space, into);
}

static portal_code run_get(const portal_event *call, portal_writer *into, const void *space) {
  return portal_space_get(space, call->body, into);
}

static portal_code run_set(const portal_event *call, portal_writer *into, const void *space) {
  portal_bytes path, value;
  (void)into;
  return split(call->body, &path, &value) == 2 ? portal_space_set(space, path, value) : PORTAL_UNKNOWN;
}

static portal_code run_call(const portal_event *call, portal_writer *into, const void *space) {
  portal_bytes path, payload;
  uint32_t items = split(call->body, &path, &payload);
  return items ? portal_space_call(space, path, items == 2 ? payload : PORTAL_NONE, into) : PORTAL_UNKNOWN;
}

// The observer is the caller's connection, which is never 0, so failed means that the table is full.
static portal_code run_observe(const portal_event *call, portal_writer *into, const void *space) {
  portal_bytes path, flag;
  uint32_t items = split(call->body, &path, &flag);
  portal_reader r = portal_reader_of(flag);
  bool stop = items == 2 && portal_read_bool(&r);
  if (!items || (items == 2 && (!r.at || r.at != r.end))) return PORTAL_UNKNOWN;
  portal_code code = portal_space_observe(space, call->ref.connection, path, stop);
  if (code == PORTAL_FAILED) portal_write_text(into, "too many observations");
  return code;
}

// portal_space_valid, for the space that the core passes.
static bool check(const void *space) {
  return portal_space_valid(space);
}

static const portal_action actions[] = { { "schema", run_schema }, { "get", run_get }, { "set", run_set }, { "call", run_call },
                                         { "observe", run_observe } };

const portal_actions portal_space_actions = { "space", actions, sizeof actions / sizeof *actions, check };

// A connection that is no longer in the core has ended, in whatever way: its observations are removed.
//
// A connection gets one call of `changed` at a time, for all of its observations that have a change. The next one waits
// for the reply. A host accepts a visitor's call only while none of its own entries is unacknowledged, so with a call
// for every change, a space that changes all the time would never accept a call of an observer again.
void portal_space_notify(const portal_space *space, portals_core *core) {
  static const uint8_t everything[] = { 0x80 }; // [], the path of the space itself
  for (size_t i = 0; space->observations && i < PORTAL_SPACE_MAX_OBSERVATIONS; i++) {
    portal_space_observation *list = space->observations->list, *o = &list[i];
    if (!o->connection) continue;
    size_t slot = 0;
    while (slot < PORTAL_MAX_CONNECTIONS && getFromState(&getFromState(core, connections)[slot], handle) != o->connection) slot++;
    if (slot == PORTAL_MAX_CONNECTIONS) *o = (portal_space_observation){ .connection = 0 };
    const portal_space_property *sent = o->changed;
    bool waits = false;
    for (size_t j = 0; sent && j < PORTAL_SPACE_MAX_OBSERVATIONS; j++) {
      if (list[j].connection != o->connection) continue;
      if (list[j].index) waits = true;
      if (list[j].changed && list[j].changed != sent) sent = space->root;
    }
    if (!sent || waits) continue;
    uint8_t room[PORTAL_SPACE_PATH_SIZE];
    portal_writer w = PORTAL_WRITER(room);
    write_path(space, sent, &w);
    portal_bytes path = portal_written(&w);
    uint32_t index = portal_call(core, o->connection, "changed", path.at ? path : (portal_bytes){ everything, sizeof everything });
    for (size_t j = 0; index && j < PORTAL_SPACE_MAX_OBSERVATIONS; j++) {
      if (list[j].connection != o->connection || !list[j].changed) continue;
      list[j].changed = NULL;
      list[j].index = index;
    }
  }
}

void portal_space_handle_event(const portal_space *space, const portal_event *event) {
  bool removes = event->code == PORTAL_UNKNOWN || event->code == PORTAL_GONE;
  for (size_t i = 0; event->type == PORTAL_REPLY && space->observations && i < PORTAL_SPACE_MAX_OBSERVATIONS; i++) {
    portal_space_observation *o = &space->observations->list[i];
    if (o->connection != event->ref.connection || o->index != event->ref.index) continue;
    if (removes) *o = (portal_space_observation){ .connection = 0 };
    else o->index = 0;
  }
}
