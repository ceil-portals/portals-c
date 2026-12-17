// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The env, the standard type of what portals expose: `"env"` on the wire. An env holds named properties: a
// property is a value, a function, or an object with properties of its own. Each is reached by its path, a list
// of names leading down from the env, as CBOR: `["limits", "high"]`, and `[]` for the env itself. The type's
// five actions are five functions here:
//
//   portal_env_schema                            the env's schema, as one node: { type, children: [{ key, type, meta }] }
//   portal_env_get     ["limits", "high"]        the value at the path. For an object, a map of its properties'
//                                                values by name, recursively. A function has no value
//   portal_env_set     ["limits", "high"], 28    writes one value
//   portal_env_call    ["nudge"], 2              runs a function with a payload, or with none, and writes its result
//   portal_env_observe ["limits"]                starts or stops an observer's notifications of the changes there
//
// Each returns PORTAL_OK or an error: PORTAL_UNKNOWN if nothing is at the path or the path is not a list of
// strings, PORTAL_DENIED if what is there cannot be read, written, called or observed, PORTAL_FAILED if a value
// is rejected, a function failed or the env holds as many observations as it can, or the code that a failed
// function returns. A result goes into the caller's writer, which reports a result that did not fit in the usual
// way: `length` greater than `capacity`.
//
// An env is defined in one statement, PORTAL_ENV, as rows made by the macros of their types: NUMBER, STRING,
// BOOLEAN, FUNCTION and OBJECT, with every attribute of a row as a named field. A value is stored in one of the
// application's variables, which its row points to with `.at`, and the application's callbacks are called where
// a row sets them: `.get` returns the value each time it is read, and `.set` is called with a value that is set,
// and may reject it, before it is written to the variable.
//
// A number is an integer, an int32_t: an incoming number outside its range is rejected. A string is a C string
// when it is sent, and its bytes with their length when it is received. A boolean is true or false.
//
// An env defined with PORTAL_ENV_OBSERVED can also be observed. An observer is a connection: after each change at
// the place it observes, at a place above it or at one under it, the env calls the observer's action `changed`
// with the path that changed. A change is a successful portal_env_set, or one that the application reports with
// portal_env_changed. Such an env keeps one table of its observations in RAM. An env defined with PORTAL_ENV keeps
// nothing in RAM, and cannot be observed.
//
// The env needs nothing from the portals core except its types, its reader and its writer, and the functions that
// portals.h defines inline: build it with the core's cbor.c. Through the core it is exposed with the type's
// actions, portal_env_actions, and the core handles its calls:
// portal_expose(&core, "thermostat", "a thermostat", portal_env_actions, &thermostat).
#ifndef PORTALS_ENV_H
#define PORTALS_ENV_H

#include "portals.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PORTAL_ENV_MAX_INPUTS
#define PORTAL_ENV_MAX_INPUTS 8 // the maximum number of rows in an `.input` of type object
#endif
#ifndef PORTAL_ENV_MAX_OBSERVED
#define PORTAL_ENV_MAX_OBSERVED 4 // observations of one env at the same time
#endif
#ifndef PORTAL_ENV_PATH_SIZE
#define PORTAL_ENV_PATH_SIZE 64 // the largest path, in bytes, that a notification carries
#endif

// ───────────────────────────────── values ────────────────────────────────────

// A value that a function receives or returns. Only the field for its type is used. A string is `length`
// bytes at `string`, or a C string if `length` is 0, and NULL is the empty string. A string that came from
// the other side is its bytes and their length, with no terminating zero.
typedef struct {
  int32_t number;
  bool boolean;
  bool failed;  // set by portal_env_error
  uint8_t code; // a portal_code, used with `failed`
  const char *string;
  size_t length;
  const char *reason; // used with `failed`: the reason as a C string, or NULL for no message
} portal_env_value;

// What a function returns: a value made by one of these, or one of its input values.
#define portal_env_number(n) ((portal_env_value){ .number = (n) })
#define portal_env_boolean(b) ((portal_env_value){ .boolean = (b) })
#define portal_env_text(s) ((portal_env_value){ .string = (s) }) // a C string
#define portal_env_nothing ((portal_env_value){ .number = 0 })
// The function failed: portal_env_error(.code = PORTAL_DENIED, .reason = "locked"). Both fields are optional.
// The code is PORTAL_FAILED if it is omitted or is not one of PORTAL_DENIED, PORTAL_UNKNOWN, PORTAL_FAILED,
// PORTAL_GONE and PORTAL_TIMEOUT. The reason is the message of the reply.
#define portal_env_error(...) ((portal_env_value){ .failed = true, __VA_ARGS__ })

// ───────────────────────────────── rows ──────────────────────────────────────

// A row's type, set by the row's macro, in the same order as the type names in the schema.
enum { PORTAL_ENV_TYPE_NUMBER, PORTAL_ENV_TYPE_STRING, PORTAL_ENV_TYPE_BOOLEAN, PORTAL_ENV_TYPE_FUNCTION, PORTAL_ENV_TYPE_OBJECT };

// A row: a property of the env, or a function's input or output, which has no key. Each type has only the
// fields that mean something for it. Each starts with the fields of `any`.
//
// A number, a string or a boolean:
//   at        the application's variable that holds the value: an int32_t, a bool, or, for a string, an array of
//             `size` chars that holds a C string. A read returns its value, unless the row has a `.get`
//   value     the value of a row with no `.at` and no `.get`, which never changes. Default: 0, the empty string
//             or false
//   get       returns the value each time it is read
//   set       is called with a value that is set, before it is written to `.at`. Returning false rejects the
//             value, and the variable is left unchanged
//   writable  the other side may set it, if there is somewhere to put the value: a `.set`, or `.at`
// A string that does not fit in `.size` with its terminating zero is rejected, as if `.set` returned false.
// A function:
//   call      runs it, with `takes` NULL if it has no `.input`
//   input     its input: one value, or an object with a row for each of several values, held in `takes` in row order
//   output    its result
// An object has its rows, written with ROWS.
//
// Through the portals core a result is built in the core's own frame buffer, so a `.get`, `.set` or `.call`
// must not make the core send, with portal_leave or portal_flush, while it runs.
typedef union portal_env_row portal_env_row;
union portal_env_row {
  struct {
    const char *key;         // its name among its sibling rows
    const char *description; // NULL if none
    uint8_t type;
  } any;
  struct {
    const char *key, *description;
    uint8_t type;
    bool writable;
    const char *unit; // NULL if none
    int32_t value, *at;
    int32_t (*get)(void);
    bool (*set)(int32_t number);
  } number;
  struct {
    const char *key, *description;
    uint8_t type;
    bool writable, value, *at;
    bool (*get)(void);
    bool (*set)(bool boolean);
  } boolean;
  struct {
    const char *key, *description;
    uint8_t type;
    bool writable;
    const char *unit;                             // NULL if none. The kind of string it holds, such as "color"
    const char *value;                            // a C string
    char *at;                                     // the application's array of `size` chars, which holds a C string
    size_t size;
    const char *(*get)(void);                     // returns a C string. NULL reads as the empty string
    bool (*set)(const char *text, size_t length); // the bytes exactly as they arrived, with no terminating zero
  } string;
  struct {
    const char *key, *description;
    uint8_t type;
    portal_env_value (*call)(const portal_env_value *takes);
    const portal_env_row *input, *output;
  } function;
  struct {
    const char *key, *description;
    uint8_t type;
    const portal_env_row *const *children;
    size_t count;
  } object;
};

// The row macros, each with the named fields of its type: PORTAL_ENV_NUMBER(.key = "period", .at = &period).
// A row is const: the only parts of an env in RAM are the application's own variables and, for an env that can
// be observed, its table of observations.
#define PORTAL_ENV_NUMBER(...) (&(const portal_env_row){ .number = { .type = PORTAL_ENV_TYPE_NUMBER, __VA_ARGS__ } })
#define PORTAL_ENV_BOOLEAN(...) (&(const portal_env_row){ .boolean = { .type = PORTAL_ENV_TYPE_BOOLEAN, __VA_ARGS__ } })
#define PORTAL_ENV_STRING(...) (&(const portal_env_row){ .string = { .type = PORTAL_ENV_TYPE_STRING, __VA_ARGS__ } })
#define PORTAL_ENV_FUNCTION(...) (&(const portal_env_row){ .function = { .type = PORTAL_ENV_TYPE_FUNCTION, __VA_ARGS__ } })
#define PORTAL_ENV_OBJECT(...) (&(const portal_env_row){ .object = { .type = PORTAL_ENV_TYPE_OBJECT, __VA_ARGS__ } })
// An object's rows, in order: PORTAL_ENV_OBJECT(.key = "limits", PORTAL_ENV_ROWS(row, row)).
#define PORTAL_ENV_ROWS(...)                                    \
  .children = (const portal_env_row *const[]){ __VA_ARGS__ }, \
  .count = sizeof((const portal_env_row *const[]){ __VA_ARGS__ }) / sizeof(const portal_env_row *)

// The macros without their prefix, if PORTAL_ENV_SHORT_NAMES is defined before this header is included.
#ifdef PORTAL_ENV_SHORT_NAMES
#define NUMBER PORTAL_ENV_NUMBER
#define STRING PORTAL_ENV_STRING
#define BOOLEAN PORTAL_ENV_BOOLEAN
#define FUNCTION PORTAL_ENV_FUNCTION
#define OBJECT PORTAL_ENV_OBJECT
#define ROWS PORTAL_ENV_ROWS
#endif

// An observation: a connection that observes a place of the env, identified by the place's row, and the change
// there that waits for portal_env_notify.
typedef struct {
  uint32_t connection;           // the observer, or 0 if this slot is free
  uint32_t index;                // the index of its last notification, or 0
  const portal_env_row *row;     // the place it observes
  const portal_env_row *changed; // what changed there and is not notified yet, or NULL
} portal_env_observation;

// The table of observations of an env that can be observed, in RAM.
typedef struct {
  portal_env_observation list[PORTAL_ENV_MAX_OBSERVED];
} portal_env_observers;

// An env, as the four macros below make it.
typedef struct {
  const portal_env_row *root;      // an object with no key: the env's rows
  portal_env_observers *observers; // its table of observations, or NULL if it cannot be observed
} portal_env;

// Defines `name`, a static const portal_env with these rows. A trailing comma after the last row is allowed.
#define PORTAL_ENV(name, ...) static const portal_env name = { PORTAL_ENV_OBJECT(PORTAL_ENV_ROWS(__VA_ARGS__)), NULL }
// The same, with the rows in an array that the application defines itself, where a directive such as #if can
// stand between two rows, as it cannot in PORTAL_ENV: `static const portal_env_row *const rows[] = { row, row };`.
#define PORTAL_ENV_FROM(name, rows) \
  static const portal_env name = { PORTAL_ENV_OBJECT(.children = (rows), .count = sizeof(rows) / sizeof *(rows)), NULL }
// PORTAL_ENV and PORTAL_ENV_FROM for an env that can be observed: each also defines the env's table of
// observations, a static portal_env_observers, all zero at the start.
#define PORTAL_ENV_OBSERVED(name, ...) \
  static const portal_env name = { PORTAL_ENV_OBJECT(PORTAL_ENV_ROWS(__VA_ARGS__)), &(portal_env_observers){ .list = { { .connection = 0 } } } }
#define PORTAL_ENV_OBSERVED_FROM(name, rows)                                                                       \
  static const portal_env name = { PORTAL_ENV_OBJECT(.children = (rows), .count = sizeof(rows) / sizeof *(rows)), \
                                   &(portal_env_observers){ .list = { { .connection = 0 } } } }

// Returns true if every row of the env can be served: every row of an object has a key, every function has a
// `.call`, every row with `.writable` has somewhere to put the value, and every string with `.at` has a `.size`.
// A row that lacks one of these compiles, and fails when it is reached.
bool portal_env_complete(const portal_env *env);

// ───────────────────────────────── the actions ───────────────────────────────

// Writes the env's schema, as one node.
portal_code portal_env_schema(const portal_env *env, portal_writer *into);
// Writes the value at `path`. For an object, a map of its properties' values by name, recursively.
portal_code portal_env_get(const portal_env *env, portal_bytes path, portal_writer *into);
// Writes one value, and records the change, as portal_env_changed_at does.
portal_code portal_env_set(const portal_env *env, portal_bytes path, portal_bytes value);
// Runs a function with `payload`, whose `at` is NULL if there is none, and writes its result, or nothing.
// If the function failed, this returns its code, and its reason is written as a string.
portal_code portal_env_call(const portal_env *env, portal_bytes path, portal_bytes payload, portal_writer *into);
// Starts or stops the observation of the place at `path` by `observer`, a connection of the core that exposes
// the env. Starting an observation that exists, or stopping one that does not, changes nothing. Returns
// PORTAL_UNKNOWN if the env cannot be observed or nothing is at the path, PORTAL_DENIED for a function, and
// PORTAL_FAILED if `observer` is 0 or every slot of the env's table is taken.
portal_code portal_env_observe(const portal_env *env, uint32_t observer, portal_bytes path, bool stop);

// ───────────────────────────────── changes ───────────────────────────────────

// Records a change at the property that `names` lead to, `count` of them, or at the env itself if `count` is 0,
// for every observation of a place at it, above it or under it. An observation keeps one change until it is
// sent: a second, different one makes it a change of the observed place itself. Recording never sends, so it
// may be done anywhere, also in a `.get`, `.set` or `.call`. Returns false, and records nothing, if no property
// is there or it is a function. In an env that cannot be observed it records nothing, and returns true.
bool portal_env_changed_at(const portal_env *env, const char *const *names, size_t count);
// The same, with one or more names: portal_env_changed(&thermostat, "limits", "high").
#define portal_env_changed(env, ...) \
  portal_env_changed_at((env), (const char *const[]){ __VA_ARGS__ }, sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(const char *))

// ───────────────────────────────── through the core ──────────────────────────

// The type `env`, its five actions, and portal_env_complete as its check. The core serves an env exposed with
// these, and the pointer it is exposed with is its portal_env. Each action runs the function above of the same
// name: `schema` takes no payload, `get` a path, `set` [path, value], `call` [path] or [path, payload], and
// `observe` [path] or [path, stop], with the caller's connection as the observer. A payload of another form
// results in unknown, and a full table of observations in failed, with the message "too many observations".
extern const portal_actions portal_env_actions;

// Queues the changes recorded since its last call on `core`, the core that exposes the env: for each, a call of the
// observer's action `changed` with the path that changed. One change is one call per connection, however many of
// the connection's observations it concerns. A change that finds no space in the connection's queue waits for the
// next call. First it removes the observations of every connection that `core` no longer holds, however that
// connection ended. The application calls it once per loop iteration, before portal_flush. It keeps a path of
// PORTAL_ENV_PATH_SIZE bytes on the stack, and a path that does not fit is sent as [].
void portal_env_notify(const portal_env *env, portals_core *core);
// Removes the observations that a notification was for, if the reply to it is unknown, as from a visitor that has
// no action `changed`, or gone. The application passes every event of the core to it. Every other event is ignored.
void portal_env_event(const portal_env *env, const portal_event *event);

#ifdef __cplusplus
}
#endif

#endif
