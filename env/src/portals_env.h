// Copyright (c) 2026 ceil.dev
// SPDX-License-Identifier: MIT

// The env, the standard type of what portals expose: `"env"` on the wire. An env holds its properties by name:
// a property is a value, a function, or has properties of its own. Each is reached by its path, a list of names
// from the env down, as CBOR: `["limits", "high"]`, and `[]` for the env itself. The four actions of the type are
// four functions here:
//
//   portal_env_schema                           what the env holds, as one node: { type, children: [{ key, type, meta }] }
//   portal_env_get    ["limits", "high"]        the value there. For what has properties of its own, a map of
//                                               their values by name, and so on down. A function has no value
//   portal_env_set    ["limits", "high"], 28    writes one value
//   portal_env_call   ["nudge"], 2              runs a function with a payload, or with none, and writes what it gives
//
// Each answers PORTAL_OK or an error: PORTAL_UNKNOWN when nothing is at the path or the path is not a list
// of texts, PORTAL_DENIED when what is there cannot be read, written or called, PORTAL_FAILED when a value
// is not taken or a function failed, or the code that a failed function gives. An answer goes into the
// caller's writer, which shows one that did not fit as it always does: `length` past `capacity`.
//
// A program writes its env in one statement, PORTAL_ENV, as rows made by their types: NUMBER,
// STRING, BOOLEAN, FUNCTION and OBJECT, with every fact of a row a named field. A value lives in a
// variable of the program, which its row points at with `.at`, and the program's functions step in where
// a row names them: `.get` gives a value each time it is read, and `.set` takes a value that is set, or
// refuses it, before it is written to the variable.
//
// A number is a whole number, an int32_t: a number that comes in outside its range is not taken. A text
// is a C string when it goes out, and its bytes with their length when it comes in. A boolean is true or
// false.
//
// The env needs nothing of the portals core but its types, its reader and its writer: build it with the core's
// cbor.c. Through the core it is exposed with the type's four actions, portal_env_actions, and the core answers
// its calls: portal_expose(&core, "thermostat", "a thermostat", portal_env_actions, &thermostat).
#ifndef PORTALS_ENV_H
#define PORTALS_ENV_H

#include "portals.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PORTAL_ENV_MAX_INPUTS
#define PORTAL_ENV_MAX_INPUTS 8 // the most rows an `.input` of type object has
#endif

// ───────────────────────────────── values ────────────────────────────────────

// A value that a function takes or gives. The field of its type is the one that counts. A text is `length`
// bytes at `string`, or a C string when `length` is 0, and NULL is the empty text: a text that came from
// the other side is its bytes and their length, with no zero after them.
typedef struct {
  int32_t number;
  bool boolean;
  bool failed;  // made by portal_env_error
  uint8_t code; // with `failed`: a portal_code
  const char *string;
  size_t length;
  const char *reason; // with `failed`: why, a C string. NULL: nothing is said
} portal_env_value;

// What a function returns: a value made by one of these, or one of the values it takes.
#define portal_env_number(n) ((portal_env_value){ .number = (n) })
#define portal_env_boolean(b) ((portal_env_value){ .boolean = (b) })
#define portal_env_text(s) ((portal_env_value){ .string = (s) }) // a C string
#define portal_env_nothing ((portal_env_value){ .number = 0 })
// The function failed: portal_env_error(.code = PORTAL_DENIED, .reason = "locked"), each field when there
// is something to say. The code is PORTAL_FAILED when it is left out or is not one of PORTAL_DENIED,
// PORTAL_UNKNOWN, PORTAL_FAILED, PORTAL_GONE and PORTAL_TIMEOUT. The reason is the message of the answer.
#define portal_env_error(...) ((portal_env_value){ .failed = true, __VA_ARGS__ })

// ───────────────────────────────── rows ──────────────────────────────────────

// A row's type, which its maker sets, in the order of their names in the schema.
enum { PORTAL_ENV_TYPE_NUMBER, PORTAL_ENV_TYPE_STRING, PORTAL_ENV_TYPE_BOOLEAN, PORTAL_ENV_TYPE_FUNCTION, PORTAL_ENV_TYPE_OBJECT };

// A row: a property of the env, or what a function takes or gives, which has no key. Each type has the
// fields that mean something for it, and only those. All start as `any` does.
//
// A number, a text or a boolean:
//   at        the program's variable that holds the value: an int32_t, a bool, or for a text an array of
//             `size` chars that holds a C string. A read takes the variable, unless the row has a `.get`
//   value     the value of a row with no `.at` and no `.get`, which never changes: 0, the empty text or false
//             when it is left out
//   get       gives the value each time it is read
//   set       takes a value that is set, before it is written to `.at`. False refuses it, and the variable stays
//   writable  the other side may set it, when there is a place for the value: a `.set`, or `.at`
// A text that does not fit `.size` with its zero is refused as a `.set` that returns false is.
// A function:
//   call      runs it, with `takes` NULL when it has no `.input`
//   input     what it takes: one value, or an object with a row for each of several, which come in its order
//   output    what it gives
// An object has its rows, written with ROWS.
//
// Through the portals core an answer is built in the core's own frame buffer, so a `.get`, `.set` or `.call`
// does not make the core send, with portal_leave or portal_flush, while it runs.
typedef union portal_env_row portal_env_row;
union portal_env_row {
  struct {
    const char *key;         // its name among the rows beside it
    const char *description; // NULL: none
    uint8_t type;
  } any;
  struct {
    const char *key, *description;
    uint8_t type;
    bool writable;
    const char *unit; // NULL: none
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
    const char *unit;                             // NULL: none. What kind of text it holds, such as "color"
    const char *value;                            // a C string
    char *at;                                     // `size` chars of the program's, which hold a C string
    size_t size;
    const char *(*get)(void);                     // a C string. NULL reads as the empty text
    bool (*set)(const char *text, size_t length); // the bytes as they came, with no zero after them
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

// The makers of rows, each with the named fields of its type: PORTAL_ENV_NUMBER(.key = "period", .at = &period).
// A row is const: of an env, only the program's own variables are in RAM.
#define PORTAL_ENV_NUMBER(...) (&(const portal_env_row){ .number = { .type = PORTAL_ENV_TYPE_NUMBER, __VA_ARGS__ } })
#define PORTAL_ENV_BOOLEAN(...) (&(const portal_env_row){ .boolean = { .type = PORTAL_ENV_TYPE_BOOLEAN, __VA_ARGS__ } })
#define PORTAL_ENV_STRING(...) (&(const portal_env_row){ .string = { .type = PORTAL_ENV_TYPE_STRING, __VA_ARGS__ } })
#define PORTAL_ENV_FUNCTION(...) (&(const portal_env_row){ .function = { .type = PORTAL_ENV_TYPE_FUNCTION, __VA_ARGS__ } })
#define PORTAL_ENV_OBJECT(...) (&(const portal_env_row){ .object = { .type = PORTAL_ENV_TYPE_OBJECT, __VA_ARGS__ } })
// An object's rows, in order: PORTAL_ENV_OBJECT(.key = "limits", PORTAL_ENV_ROWS(row, row)).
#define PORTAL_ENV_ROWS(...)                                    \
  .children = (const portal_env_row *const[]){ __VA_ARGS__ }, \
  .count = sizeof((const portal_env_row *const[]){ __VA_ARGS__ }) / sizeof(const portal_env_row *)

// The makers without their prefix, when the program defines PORTAL_ENV_SHORT_NAMES before it includes this.
#ifdef PORTAL_ENV_SHORT_NAMES
#define NUMBER PORTAL_ENV_NUMBER
#define STRING PORTAL_ENV_STRING
#define BOOLEAN PORTAL_ENV_BOOLEAN
#define FUNCTION PORTAL_ENV_FUNCTION
#define OBJECT PORTAL_ENV_OBJECT
#define ROWS PORTAL_ENV_ROWS
#endif

// An env, as PORTAL_ENV makes it.
typedef struct {
  const portal_env_row *root; // an object with no key: the env's rows
} portal_env;

// Defines `name`, a static const portal_env with these rows. A comma after the last row is taken.
#define PORTAL_ENV(name, ...) static const portal_env name = { PORTAL_ENV_OBJECT(PORTAL_ENV_ROWS(__VA_ARGS__)) }
// The same, with the rows in an array the program wrote itself, where a directive such as #if can stand between
// two rows, as it cannot in PORTAL_ENV: `static const portal_env_row *const rows[] = { row, row };`.
#define PORTAL_ENV_FROM(name, rows) \
  static const portal_env name = { PORTAL_ENV_OBJECT(.children = (rows), .count = sizeof(rows) / sizeof *(rows)) }

// True when every row of the env can be answered: each row of an object has a key, each function a `.call`,
// each row that says `.writable` a place for the value, and each text with `.at` its `.size`. A row that lacks
// one builds, and fails when it is reached.
bool portal_env_complete(const portal_env *env);

// ───────────────────────────────── the actions ───────────────────────────────

// What the env holds, as one node of the schema.
portal_code portal_env_schema(const portal_env *env, portal_writer *into);
// The value at `path`. For what has properties of its own, a map of their values by name, and so on down.
portal_code portal_env_get(const portal_env *env, portal_bytes path, portal_writer *into);
// Writes one value.
portal_code portal_env_set(const portal_env *env, portal_bytes path, portal_bytes value);
// Runs a function with `payload`, whose `at` is NULL when there is none, and writes what it gives, or nothing.
// A function that failed is answered with its code, and its reason is written as a text.
portal_code portal_env_call(const portal_env *env, portal_bytes path, portal_bytes payload, portal_writer *into);

// ───────────────────────────────── through the core ──────────────────────────

// The type `env`, its four actions, and portal_env_complete as its check: an env exposed with it is answered by
// the core, and the pointer it is exposed with is its portal_env. Each action runs the function above of its
// name: `schema` takes no payload, `get` a path, `set` [path, value], and `call` [path] or [path, payload]. A
// payload of another form is unknown.
extern const portal_actions portal_env_actions;

#ifdef __cplusplus
}
#endif

#endif
