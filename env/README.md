# The env

A small C library for envs. An env is the standard type of what portals expose, `"env"` on the wire. It holds named properties: values that are read and written, functions that are called, and objects that have properties of their own. You define an env in one statement, with a row for each property, and the library implements the type's four actions from those rows and reads and writes the CBOR. Each value is stored in one of your variables, which its row points to. For values that must be computed, validated or forwarded, you provide getter and setter callbacks.

The rows are constant, so on a small device they stay in flash, and the only part of an env in RAM is your own variables. The library allocates nothing.

The env can be used on its own: it is four plain functions, which need only the CBOR reader and writer of the portals core in `../core`. Through the core, the same four functions are the env's actions, `portal_env_actions`, so that other programs can enter the env and call them.

## An env

```c
#define PORTAL_ENV_SHORT_NAMES
#include "portals_env.h"

static int32_t celsius = 18, target = 21, low = 5, high = 30;

// Accepts a target within the limits.
static bool check_target(int32_t degrees) {
  return degrees >= low && degrees <= high;
}

// Moves the target up by the given number of degrees, and returns the new target.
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

`PORTAL_ENV(name, rows...)` defines `name`, a `static const portal_env`. A trailing comma after the last row is allowed. An env must be defined in a C file: a C++ compiler does not accept its rows.

From the thermostat, the other side reads `{ "celsius": 18, "target": 21, "limits": { "low": 5, "high": 30 } }`. It may set `target`: `check_target` rejects 40 and accepts 25. Calling `nudge` with 2 then returns 27.

Inside `PORTAL_ENV`, a row cannot have an `#if` in front of it. Put rows that are built conditionally in an array of your own, where a directive can stand between two rows as anywhere in C, and make the env from that array with `PORTAL_ENV_FROM(name, rows)`:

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

Each type has a macro that makes its rows, and every attribute of a row is a named field:

| Macro | Type | Fields |
| --- | --- | --- |
| `NUMBER` | `number` | `.key`, `.description`, `.unit`, `.at`, `.value`, `.get`, `.set`, `.writable` |
| `STRING` | `string` | `.key`, `.description`, `.unit`, `.at`, `.size`, `.value`, `.get`, `.set`, `.writable` |
| `BOOLEAN` | `boolean` | `.key`, `.description`, `.at`, `.value`, `.get`, `.set`, `.writable` |
| `FUNCTION` | `function` | `.key`, `.description`, `.call`, `.input`, `.output` |
| `OBJECT` | `object` | `.key`, `.description`, and its rows, in `ROWS(row, row)` |

- `.key` is the row's name among its sibling rows. A function's input and output are rows with no key: `.input = NUMBER(.unit = "°C")`.
- The compiler rejects a field that the row's type does not have, such as `.writable` on a function or `.call` on a number. `.get` and `.set` are typed for their row, and the compiler also rejects a function of another type.
- For a number, `.unit` is its unit of measurement. For a string, it states what kind of string it holds: `STRING(.key = "color", .unit = "color")` for `#rrggbb`.
- Rows are `const`. Every string in a row (`.key`, `.description`, `.unit`, and the `.value` of a string row) is a C string.

The macros carry the library's prefix: `PORTAL_ENV_NUMBER`, `PORTAL_ENV_STRING`, `PORTAL_ENV_BOOLEAN`, `PORTAL_ENV_FUNCTION`, `PORTAL_ENV_OBJECT` and `PORTAL_ENV_ROWS`. If you define `PORTAL_ENV_SHORT_NAMES` before you include `portals_env.h`, you also get them without the prefix, as used on this page: `NUMBER`, `STRING`, `BOOLEAN`, `FUNCTION`, `OBJECT` and `ROWS`.

## Values: variables and callbacks

A number, a string or a boolean is stored in one of your variables, which its row points to with `.at`: an `int32_t`, a `bool`, or, for a string, an array of `.size` chars that holds a C string.

- **`.at`.** A read returns the variable's value. A value that is set is written to the variable, after `.set` if the row has one. A string that does not fit in `.size` with its terminating zero is rejected, in the same way as a value that `.set` rejects.
- **`.get`.** If a row has `.get`, it is called each time the value is read, and its return value is the value; the variable is not read.
- **`.set`.** If a row has `.set`, it is called with each value that is set, before the value is written to the variable. It returns false to reject the value: `set` then returns `failed`, and the variable is left unchanged.
- **`.value`.** A row with neither `.at` nor `.get` has its `.value`, which never changes. If `.value` is omitted, it is 0, the empty string or false.

Your code can read and change these variables at any time. What it writes there does not go through `.set`, and the other side's next read returns it.

| Type | `.get` | `.set` |
| --- | --- | --- |
| `number` | `int32_t get(void)` | `bool set(int32_t number)` |
| `string` | `const char *get(void)`, returning a C string. NULL reads as the empty string | `bool set(const char *text, size_t length)` |
| `boolean` | `bool get(void)` | `bool set(bool boolean)` |

A number is an integer from -2147483648 to 2147483647, an `int32_t`; a number outside that range is rejected. A `.set` receives a string as its bytes exactly as they arrived: `length` bytes, with no terminating zero.

## What can be set

The other side may set a row if the row has `.writable = true` and somewhere to store the value: `.at`, `.set`, or both.

So a row with neither cannot be set, even with `.writable`. `writable` in the schema reports exactly this, and a `set` on a row that cannot be set returns `denied`.

## A complete env

`portal_env_complete(&env)` returns true if every row can be served: every row in an object has a `.key`, every function has a `.call`, every row with `.writable` has somewhere to store the value (`.at` or `.set`), and every string with `.at` also has `.size`. A row that lacks one of these compiles, and fails when the other side reaches it. Through the core, an env that is not complete is not exposed.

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

Only the field for the value's type is used. A string is `length` bytes at `string`, or a C string if `length` is 0. `failed`, `code` and `reason` are for errors.

`.input` describes what the function takes. The library reads the payload into `takes` before the function runs:

- Without an `.input`, `takes` is NULL, and any payload that arrives is ignored.
- With an `.input` of type `number`, `string` or `boolean`, there is one value, `takes[0]`. The payload must be a single value of that type.
- With an `.input` of type `object`, there is one value for each of its rows, `takes[0]`, `takes[1]` and so on, in row order. The payload must be a map with each of their keys exactly once and no other keys, each with a value of its row's type: `number`, `string` or `boolean`. An `.input` has at most `PORTAL_ENV_MAX_INPUTS` rows (default: 8, set with `-D`).

If the payload does not match, `call` returns `failed` with the message "the payload does not match the expected type", and the function is not run. A string in the payload is its bytes exactly as they arrived, with no terminating zero.

What the function returns is the result of the call, written as its `.output` declares:

```c
return portal_env_number(target);                        // a number
return portal_env_text("done");                          // a string, from a C string
return portal_env_boolean(true);                         // true or false
return portal_env_nothing;                               // no result
return takes[0];                                         // an input value, returned unchanged
return portal_env_error(.reason = "the motor is busy");  // failed, with a reason
return portal_env_error(.code = PORTAL_DENIED, .reason = "locked by the owner");
return portal_env_error();                               // failed, with no message
```

Without an `.output`, the return value is ignored unless it is an error. If the function returns an error, `call` returns the error's `.code`, which is `failed` if it is omitted or is not one of `denied`, `unknown`, `failed`, `gone` and `timeout`, with its `.reason` as the message. A function may return a string it received unchanged, of any length, including the empty string.

## The actions

A path is a list of names leading down from the env, such as `["limits", "high"]`. The empty list `[]` is the env itself.

| Action | Payload through the core | Returns | Errors |
| --- | --- | --- | --- |
| `schema` | none | The env's schema, as one node | |
| `get` | a path | The value at the path. For an object, a map of its properties' values by name, recursively | `unknown`, `denied` |
| `set` | `[path, value]` | Nothing | `unknown`, `denied`, `failed` |
| `call` | `[path]` or `[path, payload]` | The function's result, or nothing | `unknown`, `denied`, `failed`, or the code of the function's error |

- `unknown`: nothing exists at the path, or the path is not a list of strings. Through the core, a payload of another form also results in `unknown`.
- `denied`: the operation is not possible on what is at the path. A function has no value to get or set, an object cannot be set as a whole, a row that cannot be set is not set, and only a function can be called.
- `failed`: the value is rejected, or the function failed and its message says why. Through the core, a result that does not fit also results in `failed`.

A map of values omits functions, since a function has no value.

## The schema

The schema is one node, for the env itself. A node has:

| Key | Description |
| --- | --- |
| `key` | Its name among its siblings, in every node of a `children` list |
| `type` | `number`, `string`, `boolean`, `function`, or `object` for a property that has properties of its own |
| `meta` | Any other information about it. Omitted if there is none |
| `children` | For `object`: its properties as a list, in order, each one a node |

`meta` may contain:

| Key | Description |
| --- | --- |
| `description` | A string, if the row has one |
| `unit` | A string, if the row has one |
| `writable` | `true` if the row can be set |
| `input` | For a function: its input, as a node |
| `output` | For a function: its output, as a node |

A node under `input` or `output` describes a value that is passed, not a property. It has `type`, a `meta` with `description` and `unit` if the row has them, and `children` if its type is `object`. It has no `key`, and its `meta` has no `writable`, `input` or `output`.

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

## The env on its own

Add `src/portals_env.c` and the core's `src/cbor.c` to your build, with both `src` folders on the include path, and include `portals_env.h`. The four actions are four functions:

```c
portal_code portal_env_schema(const portal_env *env, portal_writer *into);
portal_code portal_env_get(const portal_env *env, portal_bytes path, portal_writer *into);
portal_code portal_env_set(const portal_env *env, portal_bytes path, portal_bytes value);
portal_code portal_env_call(const portal_env *env, portal_bytes path, portal_bytes payload, portal_writer *into);
```

Each returns `PORTAL_OK` or an error, as listed in [The actions](#the-actions). A path, a value and a payload are CBOR. A path is a list of strings with nothing after it, written with the core's writer:

```c
uint8_t path[32], room[64];
portal_writer at = PORTAL_WRITER(path);
portal_write(&at, PORTAL_LIST, 2);
portal_write_text(&at, "limits");
portal_write_text(&at, "high");

portal_writer into = PORTAL_WRITER(room);
portal_code code = portal_env_get(&thermostat, portal_written(&at), &into);
```

On `PORTAL_OK`, the value is `portal_written(&into)`. The empty path `[]` is the single byte `0x80`, and a `get` on it returns every value of the env in one map:

```c
static const uint8_t everything[] = { 0x80 };
portal_env_get(&thermostat, (portal_bytes){ everything, 1 }, &into);
```

The result is written into the caller's writer. If it does not fit, the writer shows this in the usual way: `into.length` is greater than `into.capacity`, and `portal_written(&into)` is `PORTAL_NONE`. If `portal_env_call` returns an error, the writer holds the function's reason as a string, if it has one.

Every byte of a path, a value or a payload may come from another program. The library reads them only with the core's reader, compares a name only with the keys of the rows, and passes your functions only values that it has read completely.

## Through the portals core

Also add the core's `src/portals.c`. Expose the env with the type's four actions, and with the env as the pointer that the core passes to them:

```c
portal_expose(&core, "thermostat", "a thermostat", portal_env_actions, &thermostat);
```

The core then handles every call into the env itself: a call to `schema`, `get`, `set` or `call`, with the payload shown in [The actions](#the-actions), runs the function of the same name, and its result is the reply. Any other name results in `unknown`. `@describe` returns `{ "id": "thermostat", "description": "a thermostat", "type": "env", "actions": {} }`. `portal_expose` returns false if the env is not complete, in addition to the core's own reasons. Access is decided by the `allow` member of the core's table: a core whose table has no `allow` denies every visitor.

## The limits

Through the core, a result is built in the core's own buffer for its next frame, which is free while a call is handled. So a `.get`, `.set` or `.call` must not make the core send, with `portal_leave` or `portal_flush`, while it runs. A result that does not fit in one of the core's frames gets the reply `failed`. With the core's default limits, a frame carries a result of about 200 bytes. A schema quickly needs more: if your schema is larger, build your program with a larger frame, such as `-DPORTAL_FRAME_SIZE=1024`.

On its own, the env has no limit other than `PORTAL_ENV_MAX_INPUTS`: the output space is the caller's writer. One call keeps `PORTAL_ENV_MAX_INPUTS` values on the stack, 20 bytes each on a 32-bit processor.

## Testing

```sh
make test   # two programs: the env on its own, built without portals.c, then the env and a visitor through the core;
            # then three rows that must not compile
```

Each program prints one line per result and exits with status 1 if a result is wrong. Then `tests/alone.c` is compiled three more times, each time with a row that the compiler must reject, and each rejection prints one line. The tests need a C compiler. The build output goes to `build/`, or to the folder set with `BUILD=`.
