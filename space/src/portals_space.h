// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// A space is the standard type of what portals expose, `"space"` on the wire: organised data and functions. It has
// named properties: a property is a value, a function, or an object with its own properties. Each is identified by
// its path, a list of property names from the space down, as CBOR: `["limits", "high"]`, and `[]` for the space
// itself. The type's five actions are five functions here:
//
//   portal_space_schema                          the space's schema, as one node: { type, children: [{ key, type, meta }] }
//   portal_space_get     ["limits", "high"]      the value at the path. For an object, a map of its properties'
//                                                values by name, recursively. A function has no value
//   portal_space_set     ["limits", "high"], 28  writes one value
//   portal_space_call    ["nudge"], 2            runs a function with a payload, or with none, and writes its result
//   portal_space_observe ["limits"]              starts or stops an observer's notifications of changes at the path
//
// Each returns PORTAL_OK or an error: PORTAL_UNKNOWN if no property is at the path or the path is not a list of
// strings, PORTAL_DENIED if the property there cannot be read, written, called or observed, PORTAL_FAILED if a value
// is rejected, a function failed or the space has the maximum number of observations, or the code that a failed
// function returns. A result is written into the caller's writer, which reports a result that did not fit in the usual
// way: `length` greater than `capacity`.
//
// A space is defined in one statement, PORTAL_SPACE, as a list of properties, each made by the macro of its type:
// NUMBER, STRING, BOOLEAN, FUNCTION or OBJECT, with every attribute as a named field. A value is stored in one of the
// application's variables, which its property points to with `.at`, and the application's callbacks are called if a
// property has them: `.get` returns the value each time it is read, and `.set` is called with a value that is set,
// and may reject it, before it is written to the variable.
//
// A number is an integer, an int32_t: an incoming number outside its range is rejected. A string is a C string
// when it is sent, and its bytes with their length when it is received. A boolean is true or false.
//
// A space defined with PORTAL_SPACE_OBSERVABLE can also be observed. An observer is a connection: after each change at
// a path that it observes, above it or under it, the space calls the observer's action `changed` with the path that
// changed. A change is a successful portal_space_set, or one that the application reports with portal_space_changed.
// Such a space keeps one table of its observations in RAM. A space defined with PORTAL_SPACE keeps nothing in RAM,
// and cannot be observed.
//
// A space needs nothing from the portals core except its types, its reader and its writer, and the functions that
// portals.h defines inline: build it with the core's cbor.c. Through the core it is exposed with the type's
// actions, portal_space_actions, and the core handles its calls:
// portal_expose(&core, "thermostat", "a thermostat", portal_space_actions, &thermostat).
#ifndef PORTALS_SPACE_H
#define PORTALS_SPACE_H

#include "portals.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PORTAL_SPACE_MAX_INPUTS
#define PORTAL_SPACE_MAX_INPUTS 8 // the maximum number of properties in an `.input` of type object
#endif
#ifndef PORTAL_SPACE_MAX_OBSERVATIONS
#define PORTAL_SPACE_MAX_OBSERVATIONS 4 // observations of one space at the same time
#endif
#ifndef PORTAL_SPACE_PATH_SIZE
#define PORTAL_SPACE_PATH_SIZE 64 // the largest path, in bytes, that a notification carries
#endif

// ───────────────────────────────── values ────────────────────────────────────

// A value that a function receives or returns. Only the field for its type is used. A string is `length`
// bytes at `string`, or a C string if `length` is 0, and NULL is the empty string. A string that came from
// the visitor is its bytes and their length, with no terminating zero.
typedef struct {
  int32_t number;
  bool boolean;
  bool failed;  // set by portal_space_error
  uint8_t code; // a portal_code, used with `failed`
  const char *string;
  size_t length;
  const char *reason; // used with `failed`: the reason as a C string, or NULL for no message
} portal_space_value;

// What a function returns: a value made by one of these, or one of its input values.
#define portal_space_number(n) ((portal_space_value){ .number = (n) })
#define portal_space_boolean(b) ((portal_space_value){ .boolean = (b) })
#define portal_space_text(s) ((portal_space_value){ .string = (s) }) // a C string
#define portal_space_none ((portal_space_value){ .number = 0 })
// The function failed: portal_space_error(.code = PORTAL_DENIED, .reason = "locked"). Both fields are optional.
// The code is PORTAL_FAILED if it is omitted or is not one of PORTAL_DENIED, PORTAL_UNKNOWN, PORTAL_FAILED,
// PORTAL_GONE and PORTAL_TIMEOUT. The reason is the message of the reply.
#define portal_space_error(...) ((portal_space_value){ .failed = true, __VA_ARGS__ })

// ───────────────────────────────── properties ────────────────────────────────

// A property's type, set by the property's macro, in the same order as the type names in the schema.
enum { PORTAL_SPACE_TYPE_NUMBER, PORTAL_SPACE_TYPE_STRING, PORTAL_SPACE_TYPE_BOOLEAN, PORTAL_SPACE_TYPE_FUNCTION, PORTAL_SPACE_TYPE_OBJECT };

// A property of a space or of an object, or a function's input or output, which has no key. Each type has only the
// fields that apply to it, and starts with the fields of `any`.
//
// A number, a string or a boolean:
//   at        the application's variable that stores the value: an int32_t, a bool, or, for a string, an array of
//             `size` chars that contains a C string. A read returns its value, unless there is a `.get`
//   value     the value if there is no `.at` and no `.get`, which never changes. Default: 0, the empty string or
//             false
//   get       returns the value each time it is read
//   set       is called with a value that is set, before it is written to `.at`. Returning false rejects the
//             value, and the variable is left unchanged
//   writable  the visitor may set it, if there is somewhere to store the value: a `.set`, or `.at`
// A string that does not fit in `.size` with its terminating zero is rejected, as if `.set` returned false.
// A function:
//   call      runs it, with `inputs` NULL if it has no `.input`
//   input     its input: one value, or an object with a property for each of several values, which are in `inputs` in
//             the order of the properties
//   output    its result
// An object has its properties, written with PROPERTIES.
//
// Through the portals core a result is built in the core's own frame buffer, so a `.get`, `.set` or `.call`
// must not make the core send, with portal_close or portal_flush, while it runs.
typedef union portal_space_property portal_space_property;
union portal_space_property {
  struct {
    const char *key;         // its name among its sibling properties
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
    const char *unit;                             // NULL if none. The kind of string, such as "color"
    const char *value;                            // a C string
    char *at;                                     // the application's array of `size` chars, which contains a C string
    size_t size;
    const char *(*get)(void);                     // returns a C string. NULL reads as the empty string
    bool (*set)(const char *text, size_t length); // the bytes exactly as they arrived, with no terminating zero
  } string;
  struct {
    const char *key, *description;
    uint8_t type;
    portal_space_value (*call)(const portal_space_value *inputs);
    const portal_space_property *input, *output;
  } function;
  struct {
    const char *key, *description;
    uint8_t type;
    const portal_space_property *const *children;
    size_t count;
  } object;
};

// The property macros, each with the named fields of its type: PORTAL_SPACE_NUMBER(.key = "period", .at = &period).
// A property is const: the only parts of a space in RAM are the application's own variables and, for an observable
// space, its table of observations.
#define PORTAL_SPACE_NUMBER(...) (&(const portal_space_property){ .number = { .type = PORTAL_SPACE_TYPE_NUMBER, __VA_ARGS__ } })
#define PORTAL_SPACE_BOOLEAN(...) (&(const portal_space_property){ .boolean = { .type = PORTAL_SPACE_TYPE_BOOLEAN, __VA_ARGS__ } })
#define PORTAL_SPACE_STRING(...) (&(const portal_space_property){ .string = { .type = PORTAL_SPACE_TYPE_STRING, __VA_ARGS__ } })
#define PORTAL_SPACE_FUNCTION(...) (&(const portal_space_property){ .function = { .type = PORTAL_SPACE_TYPE_FUNCTION, __VA_ARGS__ } })
#define PORTAL_SPACE_OBJECT(...) (&(const portal_space_property){ .object = { .type = PORTAL_SPACE_TYPE_OBJECT, __VA_ARGS__ } })
// An object's properties, in order: PORTAL_SPACE_OBJECT(.key = "limits", PORTAL_SPACE_PROPERTIES(property, property)).
#define PORTAL_SPACE_PROPERTIES(...)                                 \
  .children = (const portal_space_property *const[]){ __VA_ARGS__ }, \
  .count = sizeof((const portal_space_property *const[]){ __VA_ARGS__ }) / sizeof(const portal_space_property *)

// The macros without their prefix, if PORTAL_SPACE_SHORT_NAMES is defined before this header is included.
#ifdef PORTAL_SPACE_SHORT_NAMES
#define NUMBER PORTAL_SPACE_NUMBER
#define STRING PORTAL_SPACE_STRING
#define BOOLEAN PORTAL_SPACE_BOOLEAN
#define FUNCTION PORTAL_SPACE_FUNCTION
#define OBJECT PORTAL_SPACE_OBJECT
#define PROPERTIES PORTAL_SPACE_PROPERTIES
#endif

// An observation: one observed path of one connection, identified by the property at the path, and the change there
// that waits for portal_space_notify.
typedef struct {
  uint32_t connection;                   // the observer, or 0 if this slot is free
  uint32_t index;                        // the index of a notification for it that has no reply yet, or 0
  const portal_space_property *property; // the property at the observed path
  const portal_space_property *changed;  // the property whose change is not notified yet, or NULL
} portal_space_observation;

// The table of observations of an observable space, in RAM.
typedef struct {
  portal_space_observation list[PORTAL_SPACE_MAX_OBSERVATIONS];
} portal_space_observations;

// A space, as the four macros below make it.
typedef struct {
  const portal_space_property *root;       // an object with no key: the space's properties
  portal_space_observations *observations; // its table of observations, or NULL if it cannot be observed
} portal_space;

// Defines `name`, a static const portal_space with these properties. A trailing comma after the last one is allowed.
#define PORTAL_SPACE(name, ...) static const portal_space name = { PORTAL_SPACE_OBJECT(PORTAL_SPACE_PROPERTIES(__VA_ARGS__)), NULL }
// The same, with the properties in an array that the application defines itself. A directive such as #if is allowed
// between two properties there, but not in PORTAL_SPACE:
// `static const portal_space_property *const properties[] = { property, property };`.
#define PORTAL_SPACE_FROM(name, properties) \
  static const portal_space name = { PORTAL_SPACE_OBJECT(.children = (properties), .count = sizeof(properties) / sizeof *(properties)), NULL }
// PORTAL_SPACE and PORTAL_SPACE_FROM for an observable space: each also defines the space's table of observations, a
// static portal_space_observations, all zero at the start.
#define PORTAL_SPACE_OBSERVABLE(name, ...) \
  static const portal_space name = { PORTAL_SPACE_OBJECT(PORTAL_SPACE_PROPERTIES(__VA_ARGS__)), &(portal_space_observations){ .list = { { .connection = 0 } } } }
#define PORTAL_SPACE_OBSERVABLE_FROM(name, properties)                                                                                  \
  static const portal_space name = { PORTAL_SPACE_OBJECT(.children = (properties), .count = sizeof(properties) / sizeof *(properties)), \
                                     &(portal_space_observations){ .list = { { .connection = 0 } } } }

// Returns true if every property of the space can be served: every property has a key, every function has a `.call`,
// every `.input` is one value or an object of at most PORTAL_SPACE_MAX_INPUTS values, every property with `.writable`
// has somewhere to store the value, and every string with `.at` has a `.size`. A property that lacks one of these
// compiles, and fails when it is used.
bool portal_space_valid(const portal_space *space);

// ───────────────────────────────── the actions ───────────────────────────────

// Writes the space's schema, as one node.
portal_code portal_space_schema(const portal_space *space, portal_writer *into);
// Writes the value at `path`. For an object, a map of its properties' values by name, recursively.
portal_code portal_space_get(const portal_space *space, portal_bytes path, portal_writer *into);
// Writes one value, and records the change, as portal_space_changed_at does.
portal_code portal_space_set(const portal_space *space, portal_bytes path, portal_bytes value);
// Runs a function with `payload`, whose `at` is NULL if there is none, and writes its result, or nothing.
// If the function failed, this returns its code, and its reason is written as a string.
portal_code portal_space_call(const portal_space *space, portal_bytes path, portal_bytes payload, portal_writer *into);
// Starts or stops the observation of `path` by `observer`, a connection of the core that exposes the space. Starting
// an observation that exists, or stopping one that does not, changes nothing. Returns PORTAL_UNKNOWN if the space
// cannot be observed or no property is at the path, PORTAL_DENIED for a function, and PORTAL_FAILED if `observer` is 0
// or no slot of the space's table is free.
portal_code portal_space_observe(const portal_space *space, uint32_t observer, portal_bytes path, bool stop);

// ───────────────────────────────── changes ───────────────────────────────────

// Records a change at the path of the `count` names in `names`, or at the space itself if `count` is 0, for every
// observation of that path, of one above it or of one under it. An observation keeps one change until it is sent: a
// second, different one makes it a change at the observed path itself. Recording never sends, so it may be done
// anywhere, also in a `.get`, `.set` or `.call`. Returns false, and records nothing, if no property is at the path or if
// the property is a function. In a space that cannot be observed it records nothing, and returns true.
bool portal_space_changed_at(const portal_space *space, const char *const *names, size_t count);
// The same, with one or more names: portal_space_changed(&thermostat, "limits", "high").
#define portal_space_changed(space, ...) \
  portal_space_changed_at((space), (const char *const[]){ __VA_ARGS__ }, sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(const char *))

// ───────────────────────────────── through the core ──────────────────────────

// The type `space`, its five actions, and portal_space_valid as its check. The core serves a space exposed with these,
// and the pointer it is exposed with is its portal_space. Each action runs the function above of the same name. `schema`
// has no payload. The payload of `get` is a path, of `set` [path, value], of `call` [path] or [path, payload], and of
// `observe` [path] or [path, stop], with the caller's connection as the observer. A payload of another form results in
// unknown, and a full table of observations in failed, with the message "too many observations".
extern const portal_actions portal_space_actions;

// Queues the notifications on `core`, the core that exposes the space. For all the changes recorded at the observations
// of one connection, it queues one call of the observer's action `changed`, with the path that changed, or with [], the
// space itself, if the observations have different changes. The next call to that connection waits until the observer has
// replied to this one, or has stopped the observations that it was for. A change that waits, for that or for room in the
// connection's queue, is in a later call.
//
// First it removes the observations of every connection that `core` no longer has, however that connection ended. The
// application calls it once per loop iteration, before portal_flush. It keeps a path of PORTAL_SPACE_PATH_SIZE bytes on
// the stack, and a path that does not fit is sent as [].
void portal_space_notify(const portal_space *space, portals_core *core);
// Reads the replies to the notifications. The application must pass every event of the core to it: an observer gets no
// further notification until its reply was read. If the reply is unknown, as from a visitor that has no action
// `changed`, or gone, the observations that the notification was for are removed. Every other event is ignored.
void portal_space_handle_event(const portal_space *space, const portal_event *event);

#ifdef __cplusplus
}
#endif

#endif
