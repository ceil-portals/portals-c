# The env

A small C library for an env, the standard type of what portals expose: `"env"` on the wire. An env holds its properties by name: values that are read and written, functions that are called, and properties that have properties of their own. A program writes its env in one statement, a row for each property, and the library answers the type's four actions from it and reads and writes the CBOR. A value lives in a variable of the program, which its row points at; where a value has to be asked for, checked or sent on, the program's own functions step in.

The rows are constant, so on a small device they stay in flash: of an env, only the program's own variables are in RAM. The library allocates nothing.

The env stands by itself: four plain functions, which need only the CBOR reader and writer of the portals core in `../core`. Through the core, the same four are the env's actions, `portal_env_actions`, so that other programs can enter it and call them.

## An env

```c
#define PORTAL_ENV_SHORT_NAMES
#include "portals_env.h"

static int32_t celsius = 18, target = 21, low = 5, high = 30;

// Takes a target inside the limits.
static bool check_target(int32_t degrees) {
  return degrees >= low && degrees <= high;
}

// Moves the target up by the degrees it is given, and gives the new target.
static portal_env_value nudge(const portal_env_value *takes) {
  if (takes[0].number < 0 || takes[0].number > high - target) return portal_env_error(.reason = "the target would leave the limits");
  target += takes[0].number;
  return portal_env_number(target);
}

PORTAL_ENV(thermostat,
    NUMBER(.key = "celsius", .at = &celsius, .unit = "°C", .description = "the temperature now"),
    NUMBER(.key = "target", .at = &target, .writable = true, .set = check_target, .unit = "°C"),
    OBJECT(.key = "limits", ROWS(NUMBER(.key = "low", .at = &low, .unit = "°C"), NUMBER(.key = "high", .at = &high, .unit = "°C"))),
    FUNCTION(.key = "nudge", .call = nudge, .description = "moves the target up",
             .input = NUMBER(.unit = "°C", .description = "the degrees to move up by"),
             .output = NUMBER(.unit = "°C", .description = "the new target")),
);
```

`PORTAL_ENV(name, rows...)` defines `name`, a `static const portal_env`. A comma after the last row is taken. An env is written in a C file: a C++ compiler does not take its rows.

The thermostat's other side reads `{ "celsius": 18, "target": 21, "limits": { "low": 5, "high": 30 } }`. It may set `target`: 40 is refused by `check_target`, 25 is taken. `nudge` with 2 then gives 27.

A row cannot have an `#if` in front of it inside `PORTAL_ENV`. Rows that are built only sometimes go in an array the program writes itself, where a directive stands between two rows as anywhere in C, and `PORTAL_ENV_FROM(name, rows)` makes the env from that array:

```c
static const portal_env_row *const device_rows[] = {
    STRING(.key = "firmware", .value = "1.0.2"),
#if defined(WITH_BATTERY)
    NUMBER(.key = "battery", .unit = "%", .get = read_battery),
#endif
};
PORTAL_ENV_FROM(device, device_rows);
```

## The rows

A row is made by its type, and every fact of it is a named field:

| Maker | Type | Fields |
| --- | --- | --- |
| `NUMBER` | `number` | `.key`, `.description`, `.unit`, `.at`, `.value`, `.get`, `.set`, `.writable` |
| `STRING` | `string` | `.key`, `.description`, `.unit`, `.at`, `.size`, `.value`, `.get`, `.set`, `.writable` |
| `BOOLEAN` | `boolean` | `.key`, `.description`, `.at`, `.value`, `.get`, `.set`, `.writable` |
| `FUNCTION` | `function` | `.key`, `.description`, `.call`, `.input`, `.output` |
| `OBJECT` | `object` | `.key`, `.description`, and its rows: `ROWS(row, row)` |

- `.key` is the row's name among the rows beside it. What a function takes or gives is a row with no key: `.input = NUMBER(.unit = "°C")`.
- A field a type does not have is not a field of it, so the compiler refuses it: `.writable` on a function, `.call` on a number. `.get` and `.set` have the types of their row, and a function of another type is refused too.
- `.unit` of a number is what it is measured in. Of a text it says what kind of text it holds: `STRING(.key = "color", .unit = "color")` for `#rrggbb`.
- Rows are `const`. Every text in a row, `.key`, `.description`, `.unit` and a text's `.value`, is a C string.

The makers are named with the library's prefix: `PORTAL_ENV_NUMBER`, `PORTAL_ENV_STRING`, `PORTAL_ENV_BOOLEAN`, `PORTAL_ENV_FUNCTION`, `PORTAL_ENV_OBJECT` and `PORTAL_ENV_ROWS`. A program that defines `PORTAL_ENV_SHORT_NAMES` before it includes `portals_env.h` has them without the prefix as well, as on this page: `NUMBER`, `STRING`, `BOOLEAN`, `FUNCTION`, `OBJECT` and `ROWS`.

## Values: where they live, and where the program steps in

A number, a text or a boolean lives in a variable of the program, which its row points at with `.at`: an `int32_t`, a `bool`, or for a text an array of `.size` chars that holds a C string.

- **`.at`.** A read takes the variable. A value that is set is written to it, after `.set` when the row has one. A text that does not fit `.size` with the zero after it is refused, as a `.set` refuses.
- **`.get`.** When a row has `.get`, it is asked each time the value is read, and what it returns is the value: the variable is not read.
- **`.set`.** When a row has `.set`, it is handed a value that is set, before it is written to the variable. It returns false to refuse the value: `set` is answered `failed`, and the variable stays as it was.
- **`.value`.** A row with no `.at` and no `.get` has its `.value`, which never changes: 0, the empty text or false when it is left out.

The program reads and changes its variables as it likes. What it writes there does not pass `.set`, and the other side reads it at once.

| Type | `.get` | `.set` |
| --- | --- | --- |
| `number` | `int32_t get(void)` | `bool set(int32_t number)` |
| `string` | `const char *get(void)`, a C string. NULL reads as the empty text | `bool set(const char *text, size_t length)` |
| `boolean` | `bool get(void)` | `bool set(bool boolean)` |

A number is a whole number from -2147483648 to 2147483647, an `int32_t`: a number outside that range is not taken. A `.set` gets a text as its bytes as they came: `length` bytes, with no zero after them.

## What can be set

The other side may set a row when it says `.writable = true` and there is a place for the value: `.at`, `.set`, or both.

So a row with neither cannot be set, even with `.writable`. `writable` in the schema says exactly this, and a `set` on a row that cannot be set is answered `denied`.

## A whole env

`portal_env_complete(&env)` is true when every row can be answered: each row of an object has a `.key`, each function a `.call`, each row that says `.writable` a place for the value, and each text with an `.at` its `.size`. A row that lacks one builds, and fails when the other side reaches it. Through the core, an env that is not complete is not exposed.

## Functions

A function has `.call`:

```c
portal_env_value call(const portal_env_value *takes);

typedef struct {
  int32_t number;
  bool boolean;
  bool failed;
  uint8_t code;
  const char *string;
  size_t length;
  const char *reason;
} portal_env_value;
```

The field of a value's type is the one that counts. A text is `length` bytes at `string`, or a C string when `length` is 0. `failed`, `code` and `reason` belong to an error.

`.input` says what the function takes. The library reads the payload into `takes` before the function runs:

- No `.input`: `takes` is NULL, and a payload that came is not looked at.
- An `.input` of type `number`, `string` or `boolean`: one value, `takes[0]`. The payload has to be one value of that type.
- An `.input` of type `object`: one value for each of its rows, `takes[0]`, `takes[1]` and so on, in their order. The payload has to be a map with each of their keys once and nothing else, each with a value of its row's type: `number`, `string` or `boolean`. An `.input` has at most `PORTAL_ENV_MAX_INPUTS` rows, 8 unless it is set with `-D`.

A payload that does not fit is answered `failed` with the message "the payload is not what it takes", and the function is not run. A text that came is its bytes as they came, with no zero after them.

What a function returns is what it gives, written as its `.output` says:

```c
return portal_env_number(target);                        // a number
return portal_env_text("done");                          // a text, a C string
return portal_env_boolean(true);                         // true or false
return portal_env_nothing;                               // nothing to give
return takes[0];                                         // a value it took, passed on as it came
return portal_env_error(.reason = "the motor is busy");  // failed, and why
return portal_env_error(.code = PORTAL_DENIED, .reason = "locked by the owner");
return portal_env_error();                               // failed, nothing said
```

Without an `.output`, what it returns is not looked at, unless it is an error. An error is answered with its `.code`, which is `failed` when it is left out or is not one of `denied`, `unknown`, `failed`, `gone` and `timeout`, and its `.reason` is the message. A text a function took may be returned as it is, of any length, the empty text too.

## The actions

A path is a list of names from the env down, such as `["limits", "high"]`. The empty list `[]` is the env itself.

| Action | Payload through the core | Answer | Errors |
| --- | --- | --- | --- |
| `schema` | none | What the env holds, as one node | |
| `get` | a path | The value there. For what has properties of its own, a map of their values by name, and so on down | `unknown`, `denied` |
| `set` | `[path, value]` | Nothing | `unknown`, `denied`, `failed` |
| `call` | `[path]` or `[path, payload]` | What the function gives, or nothing | `unknown`, `denied`, `failed`, or the code of the function's error |

- `unknown`: nothing is at the path, or the path is not a list of texts. Through the core, also a payload of another form.
- `denied`: what is there cannot be done this way. A function has no value to get or set, what has properties of its own cannot be set as a whole, a row that cannot be set is not set, and only a function can be called.
- `failed`: the value is not taken, or the function failed and its message says why. Through the core, also an answer that does not fit.

A map of values leaves functions out, since a function has no value.

## The schema

The schema is one node, for the env itself. A node has:

| Key | What it is |
| --- | --- |
| `key` | Its name among its siblings, in every node of a `children` list |
| `type` | `number`, `string`, `boolean`, `function`, or `object` for what has properties of its own |
| `meta` | What else is said of it. Left out when nothing is |
| `children` | With `object`: its properties as a list, in order, each a node |

What `meta` may hold:

| Key | What it is |
| --- | --- |
| `description` | A text, when the row has one |
| `unit` | A text, when the row has one |
| `writable` | `true` when `set` takes a value there |
| `input` | With a function: what it takes, as a node |
| `output` | With a function: what it gives, as a node |

A node under `input` or `output` describes a value that is passed, not a property. It has `type`, a `meta` with `description` and `unit` when there is something to say, and `children` when its type is `object`. It has no `key`, and its `meta` has no `writable`, `input` or `output`.

For the thermostat above, the schema is:

```json
{ "type": "object", "children": [
  { "key": "celsius", "type": "number", "meta": { "description": "the temperature now", "unit": "°C" } },
  { "key": "target", "type": "number", "meta": { "unit": "°C", "writable": true } },
  { "key": "limits", "type": "object", "children": [
    { "key": "low", "type": "number", "meta": { "unit": "°C" } },
    { "key": "high", "type": "number", "meta": { "unit": "°C" } }
  ] },
  { "key": "nudge", "type": "function", "meta": {
    "description": "moves the target up",
    "input": { "type": "number", "meta": { "description": "the degrees to move up by", "unit": "°C" } },
    "output": { "type": "number", "meta": { "description": "the new target", "unit": "°C" } } } }
] }
```

## The env by itself

Add `src/portals_env.c` and the core's `src/cbor.c` to the build, with both `src` folders on the include path, and include `portals_env.h`. The four actions are four functions:

```c
portal_code portal_env_schema(const portal_env *env, portal_writer *into);
portal_code portal_env_get(const portal_env *env, portal_bytes path, portal_writer *into);
portal_code portal_env_set(const portal_env *env, portal_bytes path, portal_bytes value);
portal_code portal_env_call(const portal_env *env, portal_bytes path, portal_bytes payload, portal_writer *into);
```

Each answers `PORTAL_OK` or an error, as the errors above say. A path, a value and a payload are CBOR. A path is a list of texts and nothing after it, written with the core's writer:

```c
uint8_t path[32], room[64];
portal_writer at = PORTAL_WRITER(path);
portal_write(&at, PORTAL_LIST, 2);
portal_write_text(&at, "limits");
portal_write_text(&at, "high");

portal_writer into = PORTAL_WRITER(room);
portal_code code = portal_env_get(&thermostat, portal_written(&at), &into);
```

With `PORTAL_OK`, the value is `portal_written(&into)`. The empty path `[]` is the one byte `0x80`, and its `get` gives every value of the env in one map:

```c
static const uint8_t everything[] = { 0x80 };
portal_env_get(&thermostat, (portal_bytes){ everything, 1 }, &into);
```

The answer goes into the caller's writer. When it does not fit, the writer shows it as it always does: `into.length` is past `into.capacity`, and `portal_written(&into)` is `PORTAL_NONE`. When `portal_env_call` answers an error, the writer holds the function's reason as a text, when there is one.

Every byte of a path, a value or a payload may come from another program. The library reads them only with the core's reader, compares a name only with the keys of the rows, and hands the program's functions only values that it has read whole.

## Through the portals core

Add the core's `src/portals.c` as well. The env is exposed with the type's four actions, and the pointer the core hands them is the env:

```c
portal_expose(&core, "thermostat", "a thermostat", portal_env_actions, &thermostat);
```

The core then answers every call into the env itself: a call to `schema`, `get`, `set` or `call`, with the payload shown under "The actions", runs the function of the same name, and what it gives is the reply. Any other name is `unknown`. `@describe` answers `{ "id": "thermostat", "description": "a thermostat", "type": "env", "actions": {} }`. `portal_expose` returns false when the env is not complete, besides the reasons of the core. Who gets in is for the `allow` of the core's table to say: a core whose table has no `allow` lets nobody in.

## The limits

Through the core, an answer is built in the core's own buffer for the frame it sends next, which is free while a call is handled. So a `.get`, `.set` or `.call` does not make the core send, with `portal_leave` or `portal_flush`, while it runs. An answer that does not fit a frame of the core is replied `failed`. At the core's default limits, a frame carries an answer of about 200 bytes. A schema soon needs more: a program whose schema is larger is built with a larger frame, such as `-DPORTAL_FRAME_SIZE=1024`.

By itself, the env has no limit of its own besides `PORTAL_ENV_MAX_INPUTS`: the room is the caller's writer. One call keeps `PORTAL_ENV_MAX_INPUTS` values on the stack, 20 bytes each on a 32-bit processor.

## Check it

```sh
make test   # two programs: the env by itself, built without portals.c, then the env and a visitor through the core;
            # then three rows that must not build
```

Each program prints one line for each answer and exits 1 when an answer is wrong. Then `tests/alone.c` is built three more times, each time with a row that the compiler has to refuse, and each refusal is one line. It needs a C compiler. The built files go to `build/`, or to the folder named with `BUILD=`.
