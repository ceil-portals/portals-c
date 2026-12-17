// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The env: the five functions declared in portals_env.h, served from the application's rows, the check that
// every row can be served, the changes and their notifications, and the five as the actions the core runs. A
// path, a value and a payload come from the other side: they are read only with the core's reader, and a name is
// only compared, in full, with the keys.
#include "portals_env.h"

static const char *const types[] = { "number", "string", "boolean", "function", "object" }; // by a row's `type`

// A value can be set if its row has `.writable` and somewhere to put the value: `.set`, or `.at`.
static bool settable(const portal_env_row *at) {
  uint8_t type = at->any.type;
  return type == PORTAL_ENV_TYPE_NUMBER    ? at->number.writable && (at->number.set || at->number.at)
         : type == PORTAL_ENV_TYPE_BOOLEAN ? at->boolean.writable && (at->boolean.set || at->boolean.at)
                                           : type == PORTAL_ENV_TYPE_STRING && at->string.writable && (at->string.set || at->string.at);
}

// Writes a value of `type`.
static void write_value(uint8_t type, const portal_env_value *v, portal_writer *w) {
  if (type == PORTAL_ENV_TYPE_NUMBER) portal_write_int(w, v->number);
  if (type == PORTAL_ENV_TYPE_STRING)
    portal_write_bytes(w, PORTAL_TEXT, v->length ? (portal_bytes){ (const uint8_t *)v->string, v->length } : portal_bytes_of(v->string ? v->string : ""));
  if (type == PORTAL_ENV_TYPE_BOOLEAN) portal_write_bool(w, v->boolean);
}

// Reads one value of `type`. Returns false if the next item is not a value of that type, or is a number
// outside int32_t. A string is not copied, and the empty string is "", so that a string of length 0 is a C string.
static bool take(uint8_t type, portal_reader *r, portal_env_value *v) {
  if (type == PORTAL_ENV_TYPE_STRING) {
    portal_bytes text = portal_read_bytes(r, PORTAL_TEXT);
    v->string = text.length ? (const char *)text.at : "";
    v->length = text.length;
    return r->at != NULL;
  }
  if (type == PORTAL_ENV_TYPE_BOOLEAN) {
    v->boolean = portal_read_bool(r);
    return r->at != NULL;
  }
  v->number = portal_read_int(r);
  return type == PORTAL_ENV_TYPE_NUMBER && r->at != NULL;
}

// Returns the row named `name` among the rows of `at`, or NULL if there is none or `at` is not an object.
static const portal_env_row *row_named(const portal_env_row *at, portal_bytes name) {
  for (size_t i = 0; at->any.type == PORTAL_ENV_TYPE_OBJECT && i < at->object.count; i++)
    if (portal_is(name, at->object.children[i]->any.key)) return at->object.children[i];
  return NULL;
}

// Returns true if every row of the object `at` can be served: it has a key, a function has a `.call`, a row
// with `.writable` has somewhere to put the value, and a string with `.at` has a `.size`. The same must hold
// for the rows below it, and for the rows of a function's input and output.
static bool whole(const portal_env_row *at) {
  for (size_t i = 0; at->any.type == PORTAL_ENV_TYPE_OBJECT && i < at->object.count; i++) {
    const portal_env_row *row = at->object.children[i];
    uint8_t type = row->any.type;
    bool function = type == PORTAL_ENV_TYPE_FUNCTION;
    bool writable = type == PORTAL_ENV_TYPE_NUMBER    ? row->number.writable
                    : type == PORTAL_ENV_TYPE_BOOLEAN ? row->boolean.writable
                                                      : type == PORTAL_ENV_TYPE_STRING && row->string.writable;
    bool unsized = type == PORTAL_ENV_TYPE_STRING && row->string.at && !row->string.size;
    if (!row->any.key || (writable && !settable(row)) || (function && !row->function.call) || unsized || !whole(row)) return false;
    if (function && ((row->function.input && !whole(row->function.input)) || (row->function.output && !whole(row->function.output))))
      return false;
  }
  return true;
}

// Returns the row that `path` leads to from the env, or NULL if nothing is there or `path` is not a list of
// strings with nothing after it.
static const portal_env_row *find_row(const portal_env *env, portal_bytes path) {
  const portal_env_row *at = env->root;
  portal_reader r = portal_reader_of(path);
  for (uint32_t names = portal_read(&r, PORTAL_LIST); at && r.at && names; names--) at = row_named(at, portal_read_bytes(&r, PORTAL_TEXT));
  return r.at && r.at == r.end ? at : NULL;
}

// Writes what `get` returns for a row: its value, or a map of its rows' values by name, recursively. A
// function has no value, so the map omits it. A value is what its `.get` returns, else what is at its `.at`,
// else its `.value`.
static void answer(const portal_env_row *at, portal_writer *w) {
  uint8_t type = at->any.type;
  portal_env_value v = { .number = 0 };
  if (type == PORTAL_ENV_TYPE_NUMBER) v.number = at->number.get ? at->number.get() : at->number.at ? *at->number.at : at->number.value;
  if (type == PORTAL_ENV_TYPE_BOOLEAN) v.boolean = at->boolean.get ? at->boolean.get() : at->boolean.at ? *at->boolean.at : at->boolean.value;
  if (type == PORTAL_ENV_TYPE_STRING) v.string = at->string.get ? at->string.get() : at->string.at ? at->string.at : at->string.value;
  if (type != PORTAL_ENV_TYPE_OBJECT) {
    write_value(type, &v, w);
    return;
  }
  uint32_t values = 0;
  for (size_t i = 0; i < at->object.count; i++) values += at->object.children[i]->any.type != PORTAL_ENV_TYPE_FUNCTION;
  portal_write(w, PORTAL_MAP, values);
  for (size_t i = 0; i < at->object.count; i++)
    if (at->object.children[i]->any.type != PORTAL_ENV_TYPE_FUNCTION) {
      portal_write_text(w, at->object.children[i]->any.key);
      answer(at->object.children[i], w);
    }
}

// Writes a node of the schema: `key` in a list of children, `type`, `meta` if there is anything to put in it,
// then `children` for an object. A node under `input` or `output` describes a value that is passed: it has
// its type, description, unit and children.
static void node(const portal_env_row *at, const char *key, bool travels, portal_writer *w) {
  uint8_t type = at->any.type;
  bool function = type == PORTAL_ENV_TYPE_FUNCTION && !travels, writable = !travels && settable(at);
  const char *unit = type == PORTAL_ENV_TYPE_NUMBER ? at->number.unit : type == PORTAL_ENV_TYPE_STRING ? at->string.unit : NULL;
  const char *const said[][2] = { { "key", key }, { "type", types[type] }, { "description", at->any.description }, { "unit", unit } };
  const portal_env_row *const inout[] = { function ? at->function.input : NULL, function ? at->function.output : NULL };
  uint32_t meta = (uint32_t)((said[2][1] != NULL) + (said[3][1] != NULL) + writable + (inout[0] != NULL) + (inout[1] != NULL));
  portal_write(w, PORTAL_MAP, (uint32_t)(key != NULL) + 1 + (meta > 0) + (type == PORTAL_ENV_TYPE_OBJECT));
  for (size_t i = 0; i < 4; i++) {
    if (i == 2 && meta) { // the entries after the type go under `meta`
      portal_write_text(w, "meta");
      portal_write(w, PORTAL_MAP, meta);
    }
    if (said[i][1]) {
      portal_write_text(w, said[i][0]);
      portal_write_text(w, said[i][1]);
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
  if (type != PORTAL_ENV_TYPE_OBJECT) return;
  portal_write_text(w, "children");
  portal_write(w, PORTAL_LIST, (uint32_t)at->object.count);
  for (size_t i = 0; i < at->object.count; i++) node(at->object.children[i], at->object.children[i]->any.key, travels, w);
}

// Fills a function's input values from a payload, as its `input` describes. Returns false if the payload does
// not match.
static bool fill(const portal_env_row *input, portal_bytes payload, portal_env_value *takes) {
  portal_reader r = portal_reader_of(payload);
  bool seen[PORTAL_ENV_MAX_INPUTS] = { false };
  if (input->any.type != PORTAL_ENV_TYPE_OBJECT) return take(input->any.type, &r, takes) && r.at == r.end;
  uint32_t pairs = portal_read(&r, PORTAL_MAP);
  if (pairs != input->object.count || pairs > PORTAL_ENV_MAX_INPUTS) return false;
  for (uint32_t i = 0; i < pairs && r.at; i++) {
    portal_bytes name = portal_read_bytes(&r, PORTAL_TEXT);
    size_t child = 0;
    while (child < pairs && !portal_is(name, input->object.children[child]->any.key)) child++;
    if (child == pairs || seen[child] || !take(input->object.children[child]->any.type, &r, &takes[child])) return false;
    seen[child] = true;
  }
  return r.at && r.at == r.end;
}

// Returns how many levels below `at` the row `row` is: 0 if it is `at`, or -1 if it is not there. The places
// below a row are the rows of its objects: a function's input and output are not places of the env.
static int depth(const portal_env_row *at, const portal_env_row *row) {
  for (size_t i = 0; at != row && at->any.type == PORTAL_ENV_TYPE_OBJECT && i < at->object.count; i++) {
    int below = depth(at->object.children[i], row);
    if (below >= 0) return below + 1;
  }
  return at == row ? 0 : -1;
}

// Records a change at `row` for every observation of a place at it, above it or under it. An observation keeps
// one change: a second, different one makes it a change of the observed place itself.
static void mark(const portal_env *env, const portal_env_row *row) {
  for (size_t i = 0; env->observers && i < PORTAL_ENV_MAX_OBSERVED; i++) {
    portal_env_observation *o = &env->observers->list[i];
    if (o->connection && (depth(o->row, row) >= 0 || depth(row, o->row) >= 0)) o->changed = !o->changed || o->changed == row ? row : o->row;
  }
}

// Writes the path of `row`: the names from the env down to it.
static void write_path(const portal_env *env, const portal_env_row *row, portal_writer *w) {
  portal_write(w, PORTAL_LIST, (uint32_t)depth(env->root, row));
  for (const portal_env_row *at = env->root; at != row;) {
    size_t i = 0;
    while (depth(at->object.children[i], row) < 0) i++;
    at = at->object.children[i];
    portal_write_text(w, at->any.key);
  }
}

bool portal_env_complete(const portal_env *env) {
  return whole(env->root);
}

portal_code portal_env_schema(const portal_env *env, portal_writer *into) {
  node(env->root, NULL, false, into);
  return PORTAL_OK;
}

portal_code portal_env_get(const portal_env *env, portal_bytes path, portal_writer *into) {
  const portal_env_row *at = find_row(env, path);
  if (!at) return PORTAL_UNKNOWN;
  if (at->any.type == PORTAL_ENV_TYPE_FUNCTION) return PORTAL_DENIED; // a function has no value
  answer(at, into);
  return PORTAL_OK;
}

// A value that is set goes to `.set` first, which may reject it, then to `.at`. A string that does not fit
// in its `.size` with its terminating zero is rejected before that. A value that is not rejected is a change.
portal_code portal_env_set(const portal_env *env, portal_bytes path, portal_bytes value) {
  const portal_env_row *at = find_row(env, path);
  portal_reader r = portal_reader_of(value);
  portal_env_value v = { .number = 0 };
  if (!at) return PORTAL_UNKNOWN;
  if (!settable(at)) return PORTAL_DENIED;
  if (!take(at->any.type, &r, &v) || r.at != r.end) return PORTAL_FAILED;
  bool number = at->any.type == PORTAL_ENV_TYPE_NUMBER, boolean = at->any.type == PORTAL_ENV_TYPE_BOOLEAN;
  bool taken = number    ? !at->number.set || at->number.set(v.number)
               : boolean ? !at->boolean.set || at->boolean.set(v.boolean)
                         : (!at->string.at || v.length < at->string.size) && (!at->string.set || at->string.set(v.string, v.length));
  if (taken && number && at->number.at) *at->number.at = v.number;
  if (taken && boolean && at->boolean.at) *at->boolean.at = v.boolean;
  if (taken && !number && !boolean && at->string.at) {
    memcpy(at->string.at, v.string, v.length);
    at->string.at[v.length] = 0;
  }
  if (taken) mark(env, at);
  return taken ? PORTAL_OK : PORTAL_FAILED;
}

portal_code portal_env_call(const portal_env *env, portal_bytes path, portal_bytes payload, portal_writer *into) {
  const portal_env_row *at = find_row(env, path);
  portal_env_value takes[PORTAL_ENV_MAX_INPUTS] = { { .number = 0 } }, gives;
  if (!at) return PORTAL_UNKNOWN;
  if (at->any.type != PORTAL_ENV_TYPE_FUNCTION) return PORTAL_DENIED;
  if (at->function.input && !fill(at->function.input, payload, takes)) gives = portal_env_error(.reason = "the payload does not match the expected type");
  else gives = at->function.call(at->function.input ? takes : NULL);
  if (gives.failed && gives.reason) portal_write_text(into, gives.reason);
  if (gives.failed) return gives.code >= PORTAL_DENIED && gives.code <= PORTAL_TIMEOUT ? (portal_code)gives.code : PORTAL_FAILED;
  if (at->function.output) write_value(at->function.output->any.type, &gives, into);
  return PORTAL_OK;
}

// An observation is found by its connection and its row, and a new one takes the first free slot.
portal_code portal_env_observe(const portal_env *env, uint32_t observer, portal_bytes path, bool stop) {
  const portal_env_row *at = env->observers ? find_row(env, path) : NULL;
  portal_env_observation *spare = NULL;
  if (!at) return PORTAL_UNKNOWN;
  if (at->any.type == PORTAL_ENV_TYPE_FUNCTION) return PORTAL_DENIED; // a function has no value
  if (!observer) return PORTAL_FAILED;
  for (size_t i = 0; i < PORTAL_ENV_MAX_OBSERVED; i++) {
    portal_env_observation *o = &env->observers->list[i];
    if (o->connection == observer && o->row == at) {
      if (stop) *o = (portal_env_observation){ .connection = 0 };
      return PORTAL_OK;
    }
    if (!o->connection && !spare) spare = o;
  }
  if (stop) return PORTAL_OK; // it is not observed
  if (!spare) return PORTAL_FAILED;
  *spare = (portal_env_observation){ .connection = observer, .row = at };
  return PORTAL_OK;
}

bool portal_env_changed_at(const portal_env *env, const char *const *names, size_t count) {
  const portal_env_row *at = env->root;
  for (size_t i = 0; at && i < count; i++) at = row_named(at, portal_bytes_of(names[i]));
  if (!at || at->any.type == PORTAL_ENV_TYPE_FUNCTION) return false;
  mark(env, at);
  return true;
}

// ───────────────────────────────── through the core ──────────────────────────

// `set` takes [path, value], `call` [path] or [path, payload], and `observe` [path] or [path, stop]: splits the
// body into the path and what follows it. Returns how many items the list has, or 0 if it has another form.
static uint32_t apart(portal_bytes body, portal_bytes *path, portal_bytes *after) {
  portal_reader r = portal_reader_of(body);
  uint32_t items = portal_read(&r, PORTAL_LIST);
  path->at = r.at;
  for (uint32_t names = portal_read(&r, PORTAL_LIST); r.at && names; names--) portal_read_bytes(&r, PORTAL_TEXT);
  path->length = r.at ? (size_t)(r.at - path->at) : 0;
  *after = (portal_bytes){ r.at, r.at ? (size_t)(r.end - r.at) : 0 };
  return r.at && items == (after->length ? 2u : 1u) ? items : 0;
}

// The five actions as the core runs them, each calling the function above of the same name.
static portal_code run_schema(const portal_event *call, portal_writer *answer, const void *env) {
  (void)call;
  return portal_env_schema(env, answer);
}

static portal_code run_get(const portal_event *call, portal_writer *answer, const void *env) {
  return portal_env_get(env, call->body, answer);
}

static portal_code run_set(const portal_event *call, portal_writer *answer, const void *env) {
  portal_bytes path, value;
  (void)answer;
  return apart(call->body, &path, &value) == 2 ? portal_env_set(env, path, value) : PORTAL_UNKNOWN;
}

static portal_code run_call(const portal_event *call, portal_writer *answer, const void *env) {
  portal_bytes path, payload;
  uint32_t items = apart(call->body, &path, &payload);
  return items ? portal_env_call(env, path, items == 2 ? payload : PORTAL_NONE, answer) : PORTAL_UNKNOWN;
}

// The observer is the caller's connection, which is never 0, so failed means that the table is full.
static portal_code run_observe(const portal_event *call, portal_writer *answer, const void *env) {
  portal_bytes path, flag;
  uint32_t items = apart(call->body, &path, &flag);
  portal_reader r = portal_reader_of(flag);
  bool stop = items == 2 && portal_read_bool(&r);
  if (!items || (items == 2 && (!r.at || r.at != r.end))) return PORTAL_UNKNOWN;
  portal_code code = portal_env_observe(env, call->ref.connection, path, stop);
  if (code == PORTAL_FAILED) portal_write_text(answer, "too many observations");
  return code;
}

// portal_env_complete, for the env that the core passes in.
static bool answerable(const void *env) {
  return portal_env_complete(env);
}

static const portal_action actions[] = { { "schema", run_schema }, { "get", run_get }, { "set", run_set }, { "call", run_call },
                                         { "observe", run_observe } };

const portal_actions portal_env_actions = { "env", actions, sizeof actions / sizeof *actions, answerable };

// A connection that the core no longer holds has ended, in whatever way: its observations are removed. A change
// goes to an observer's connection with its path, and every observation of that connection whose change is at
// that path or under it is then notified, by the same call.
void portal_env_notify(const portal_env *env, portals_core *core) {
  static const uint8_t everything[] = { 0x80 }; // [], the path of the env itself
  for (size_t i = 0; env->observers && i < PORTAL_ENV_MAX_OBSERVED; i++) {
    portal_env_observation *o = &env->observers->list[i];
    if (!o->connection) continue;
    size_t slot = 0;
    while (slot < PORTAL_MAX_CONNECTIONS && getFromState(&getFromState(core, connections)[slot], handle) != o->connection) slot++;
    if (slot == PORTAL_MAX_CONNECTIONS) *o = (portal_env_observation){ .connection = 0 };
    if (!o->changed) continue;
    uint8_t room[PORTAL_ENV_PATH_SIZE];
    portal_writer w = PORTAL_WRITER(room);
    const portal_env_row *sent = o->changed;
    write_path(env, sent, &w);
    portal_bytes path = portal_written(&w);
    uint32_t index = portal_call(core, o->connection, "changed", path.at ? path : (portal_bytes){ everything, sizeof everything });
    for (size_t j = 0; index && j < PORTAL_ENV_MAX_OBSERVED; j++) {
      portal_env_observation *same = &env->observers->list[j];
      if (same->connection != o->connection || !same->changed || depth(sent, same->changed) < 0) continue;
      same->changed = NULL;
      same->index = index;
    }
  }
}

void portal_env_event(const portal_env *env, const portal_event *event) {
  bool removes = event->type == PORTAL_REPLY && (event->code == PORTAL_UNKNOWN || event->code == PORTAL_GONE);
  for (size_t i = 0; removes && env->observers && i < PORTAL_ENV_MAX_OBSERVED; i++) {
    portal_env_observation *o = &env->observers->list[i];
    if (o->connection == event->ref.connection && o->index == event->ref.index) *o = (portal_env_observation){ .connection = 0 };
  }
}
