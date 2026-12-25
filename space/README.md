# Spaces

A small C library for spaces. A space is the standard type of what portals expose, `"space"` on the wire: organised data and functions. It has named properties: values that are read and written, functions that are called, and objects that have their own properties. You define a space in one statement, as a list of its properties, and the library implements the type's actions for them and reads and writes the CBOR. Each value is stored in one of your variables, which its property points to. For values that must be computed, validated or forwarded, you provide getter and setter callbacks. A space can also be observed: a visitor requests notifications of changes, and the space calls the visitor after each change.

The definitions of the properties are constant, so on a small device they stay in flash, and the only part of a space in RAM is your own variables. An observable space, defined with `PORTAL_SPACE_OBSERVABLE`, also keeps one table of its observations in RAM. The library allocates nothing.

A space can be used on its own, with four plain functions, which need only the CBOR reader and writer of the portals core in `../core`. Through the core, the same four functions are the space's actions, `portal_space_actions`, so that other programs can enter the space and call them, and a fifth action, `observe`, notifies them of changes.

## A space

```c
#define PORTAL_SPACE_SHORT_NAMES
#include "portals_space.h"

static int32_t celsius = 18, target = 21, low = 5, high = 30;

// Accepts a target within the limits.
static bool check_target(int32_t degrees) {
  return degrees >= low && degrees <= high;
}

// Moves the target up by the given number of degrees, and returns the new target.
static portal_space_value nudge(const portal_space_value *inputs) {
  if (inputs[0].number < 0 || inputs[0].number > high - target) return portal_space_error(.reason = "the target would leave the limits");
  target += inputs[0].number;
  return portal_space_number(target);
}

PORTAL_SPACE(thermostat,
    NUMBER(.key = "celsius", .at = &celsius, .unit = "°C", .description = "the temperature now"),
    NUMBER(.key = "target", .at = &target, .writable = true, .set = check_target, .unit = "°C"),
    OBJECT(.key = "limits", PROPERTIES(NUMBER(.key = "low", .at = &low, .unit = "°C"), NUMBER(.key = "high", .at = &high, .unit = "°C"))),
    FUNCTION(.key = "nudge", .call = nudge, .description = "moves the target up",
             .input = NUMBER(.unit = "°C", .description = "the degrees to move up by"),
             .output = NUMBER(.unit = "°C", .description = "the new target")),
);
```

`PORTAL_SPACE(name, properties...)` defines `name`, a `static const portal_space`. A trailing comma after the last property is allowed. A space must be defined in a C file: a C++ compiler does not accept the macros.

From the thermostat, a visitor reads `{ "celsius": 18, "target": 21, "limits": { "low": 5, "high": 30 } }`. It may set `target`: `check_target` rejects 40 and accepts 25. Calling `nudge` with 2 then returns 27.

Inside `PORTAL_SPACE`, a property cannot have an `#if` in front of it. Put properties that are built conditionally in your own array, where a directive is allowed between two properties as anywhere in C, and make the space from that array with `PORTAL_SPACE_FROM(name, properties)`:

```c
static const portal_space_property *const device_properties[] = {
    STRING(.key = "firmware", .value = "1.0.2"),
#if defined(WITH_BATTERY)
    NUMBER(.key = "battery", .unit = "%", .get = read_battery),
#endif
};
PORTAL_SPACE_FROM(device, device_properties);
```

## The properties

Each type has a macro that defines a property of that type, and every attribute of the property is a named field:

| Macro | Type | Fields |
| --- | --- | --- |
| `NUMBER` | `number` | `.key`, `.description`, `.unit`, `.at`, `.value`, `.get`, `.set`, `.writable` |
| `STRING` | `string` | `.key`, `.description`, `.unit`, `.at`, `.size`, `.value`, `.get`, `.set`, `.writable` |
| `BOOLEAN` | `boolean` | `.key`, `.description`, `.at`, `.value`, `.get`, `.set`, `.writable` |
| `FUNCTION` | `function` | `.key`, `.description`, `.call`, `.input`, `.output` |
| `OBJECT` | `object` | `.key`, `.description`, and its properties, in `PROPERTIES(property, property)` |

- `.key` is the property's name among its sibling properties. A function's input and output are defined with the same macros, without a key: `.input = NUMBER(.unit = "°C")`.
- The compiler rejects a field that the property's type does not have, such as `.writable` on a function or `.call` on a number. `.get` and `.set` are typed for the property's type, and the compiler also rejects a function of another type.
- For a number, `.unit` is its unit of measurement. For a string, it is the kind of string: `STRING(.key = "color", .unit = "color")` for `#rrggbb`.
- Properties are `const`. Every string in the definition of a property (`.key`, `.description`, `.unit`, and the `.value` of a string) is a C string.

The macros have the library's prefix: `PORTAL_SPACE_NUMBER`, `PORTAL_SPACE_STRING`, `PORTAL_SPACE_BOOLEAN`, `PORTAL_SPACE_FUNCTION`, `PORTAL_SPACE_OBJECT` and `PORTAL_SPACE_PROPERTIES`. If you define `PORTAL_SPACE_SHORT_NAMES` before you include `portals_space.h`, you also get them without the prefix, as used on this page: `NUMBER`, `STRING`, `BOOLEAN`, `FUNCTION`, `OBJECT` and `PROPERTIES`.

## Values: variables and callbacks

A number, a string or a boolean is stored in one of your variables, which its property points to with `.at`: an `int32_t`, a `bool`, or, for a string, an array of `.size` chars that contains a C string.

- **`.at`.** A read returns the variable's value. A value that is set is written to the variable, after `.set` if the property has one. A string that does not fit in `.size` with its terminating zero is rejected, in the same way as a value that `.set` rejects.
- **`.get`.** If a property has `.get`, it is called each time the value is read, and its return value is the value; the variable is not read.
- **`.set`.** If a property has `.set`, it is called with each value that is set, before the value is written to the variable. It returns false to reject the value: `set` then returns `failed`, and the variable is left unchanged.
- **`.value`.** The value of a property with neither `.at` nor `.get` is its `.value`, which never changes. If `.value` is omitted, it is 0, the empty string or false.

Your code can read and change these variables at any time. What it writes there does not go through `.set`, and a visitor's next read returns it.

| Type | `.get` | `.set` |
| --- | --- | --- |
| `number` | `int32_t get(void)` | `bool set(int32_t number)` |
| `string` | `const char *get(void)`, returning a C string. NULL reads as the empty string | `bool set(const char *text, size_t length)` |
| `boolean` | `bool get(void)` | `bool set(bool boolean)` |

A number is an integer from -2147483648 to 2147483647, an `int32_t`; a number outside that range is rejected. A `.set` receives a string as its bytes exactly as they arrived: `length` bytes, with no terminating zero.

## What can be set

A visitor may set a property if the property has `.writable = true` and somewhere to store the value: `.at`, `.set`, or both.

So a property with neither cannot be set, even with `.writable`. `writable` in the schema reports exactly this, and a `set` on a property that cannot be set returns `denied`.

## A valid space

`portal_space_valid(&space)` returns true if every property can be served: every property has a `.key`, every function has a `.call`, every `.input` is one value or an object of at most `PORTAL_SPACE_MAX_INPUTS` values, every property with `.writable` has somewhere to store the value (`.at` or `.set`), and every string with `.at` also has `.size`. A property that lacks one of these compiles, and fails when a visitor uses it. Through the core, a space that is not valid is not exposed.

## Functions

A function has `.call`:

```c
portal_space_value call(const portal_space_value *inputs);

typedef struct {
  int32_t number;
  bool boolean;
  bool failed;
  uint8_t code;
  const char *string;
  size_t length;
  const char *reason;
} portal_space_value;
```

Only the field for the value's type is used. A string is `length` bytes at `string`, or a C string if `length` is 0. `failed`, `code` and `reason` are for errors.

`.input` describes the function's input. The library reads the payload into `inputs` before the function runs:

- Without an `.input`, `inputs` is NULL, and any payload that arrives is ignored.
- With an `.input` of type `number`, `string` or `boolean`, there is one value, `inputs[0]`. The payload must be a single value of that type.
- With an `.input` of type `object`, there is one value for each of its properties, `inputs[0]`, `inputs[1]` and so on, in the order of the properties. The payload must be a map with each of their keys exactly once and no other keys, each with a value of its property's type: `number`, `string` or `boolean`. An `.input` has at most `PORTAL_SPACE_MAX_INPUTS` properties (default: 8, set with `-D`).

If the payload does not match, `call` returns `failed` with the message "the payload does not match the expected type", and the function is not run. A string in the payload is its bytes exactly as they arrived, with no terminating zero.

What the function returns is the result of the call, written as its `.output` declares:

```c
return portal_space_number(target);                        // a number
return portal_space_text("done");                          // a string, from a C string
return portal_space_boolean(true);                         // true or false
return portal_space_none;                                  // no result
return inputs[0];                                          // an input value, returned unchanged
return portal_space_error(.reason = "the motor is busy");  // failed, with a reason
return portal_space_error(.code = PORTAL_DENIED, .reason = "locked by the owner");
return portal_space_error();                               // failed, with no message
```

Without an `.output`, the return value is ignored unless it is an error. If the function returns an error, `call` returns the error's `.code`, which is `failed` if it is omitted or is not one of `denied`, `unknown`, `failed`, `gone` and `timeout`, with its `.reason` as the message. A function may return a string it received unchanged, of any length, including the empty string.

## The actions

A path is a list of property names from the space down, such as `["limits", "high"]`. The empty list `[]` is the space itself.

| Action | Payload through the core | Returns | Errors |
| --- | --- | --- | --- |
| `schema` | none | The space's schema, as one node | |
| `get` | a path | The value at the path. For an object, a map of its properties' values by name, recursively | `unknown`, `denied` |
| `set` | `[path, value]` | Nothing | `unknown`, `denied`, `failed` |
| `call` | `[path]` or `[path, payload]` | The function's result, or nothing | `unknown`, `denied`, `failed`, or the code of the function's error |
| `observe` | `[path]`, `[path, false]` or `[path, true]` | Nothing | `unknown`, `denied`, `failed` |

- `unknown`: no property is at the path, the path is not a list of strings, or, for `observe`, the space cannot be observed. Through the core, a payload of another form also results in `unknown`.
- `denied`: the operation is not possible on the property at the path. A function has no value to get, set or observe, an object cannot be set as a whole, a property that is not `writable` in the schema cannot be set, and only a function can be called.
- `failed`: the value is rejected, the function failed and its message states why, or the space has the maximum number of observations. Through the core, a result that does not fit also results in `failed`.

A map of values omits functions, since a function has no value.

## The schema

The schema is one node, for the space itself. A node has:

| Key | Description |
| --- | --- |
| `key` | Its name among its siblings, in every node of a `children` list |
| `type` | `number`, `string`, `boolean`, `function`, or `object` for a property that has its own properties |
| `meta` | Any other information about it. Omitted if there is none |
| `children` | For `object`: its properties as a list, in order, each one a node |

`meta` may contain:

| Key | Description |
| --- | --- |
| `description` | A string, if the property has one |
| `unit` | A string, if the property has one |
| `writable` | `true` if the property can be set |
| `input` | For a function: its input, as a node |
| `output` | For a function: its output, as a node |

A node under `input` or `output` describes a value that is passed, not a property. It has `type`, a `meta` with `description` and `unit` if they are set, and `children` if its type is `object`. It has no `key`, and its `meta` has no `writable`, `input` or `output`.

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

## A space on its own

Add `src/portals_space.c` and the core's `src/cbor.c` to your build, with both `src` folders on the include path, and include `portals_space.h`. The actions `schema`, `get`, `set` and `call` are four functions:

```c
portal_code portal_space_schema(const portal_space *space, portal_writer *into);
portal_code portal_space_get(const portal_space *space, portal_bytes path, portal_writer *into);
portal_code portal_space_set(const portal_space *space, portal_bytes path, portal_bytes value);
portal_code portal_space_call(const portal_space *space, portal_bytes path, portal_bytes payload, portal_writer *into);
```

Each returns `PORTAL_OK` or an error, as listed in [The actions](#the-actions). A path, a value and a payload are CBOR. A path is a list of strings with nothing after it, written with the core's writer:

```c
uint8_t path[32], room[64];
portal_writer at = PORTAL_WRITER(path);
portal_write(&at, PORTAL_LIST, 2);
portal_write_text(&at, "limits");
portal_write_text(&at, "high");

portal_writer into = PORTAL_WRITER(room);
portal_code code = portal_space_get(&thermostat, portal_written(&at), &into);
```

On `PORTAL_OK`, the value is `portal_written(&into)`. The empty path `[]` is the single byte `0x80`, and a `get` on it returns every value of the space in one map:

```c
static const uint8_t everything[] = { 0x80 };
portal_space_get(&thermostat, (portal_bytes){ everything, 1 }, &into);
```

The result is written into the caller's writer. If it does not fit, the writer shows this in the usual way: `into.length` is greater than `into.capacity`, and `portal_written(&into)` is `PORTAL_NONE`. If `portal_space_call` returns an error, the writer contains the function's reason as a string, if it has one.

Every byte of a path, a value or a payload may come from another program. The library reads them only with the core's reader, compares a name only with the keys of the properties, and passes your functions only values that it has read completely.

## Through the portals core

Also add the core's `src/portals.c`. Expose the space with the type's actions, and with the space as the pointer that the core passes to them:

```c
portal_expose(&core, "thermostat", "a thermostat", portal_space_actions, &thermostat);
```

The core then handles every call into the space itself: a call to `schema`, `get`, `set`, `call` or `observe`, with the payload shown in [The actions](#the-actions), runs the function of the same name, and its result is the reply. Any other name results in `unknown`. `@describe` returns `{ "id": "thermostat", "description": "a thermostat", "type": "space", "actions": {} }`. `portal_expose` returns false if the space is not valid, in addition to the core's own reasons. Access is decided by the `allow` member of the core's table: a core whose table has no `allow` denies every visitor.

## Change notifications: `observe`

A visitor can request a notification each time something in a space changes. It calls `observe` with a path, and after each change at that path, above it or under it, the space calls the visitor's action `changed` with the path that changed. A notification carries the path only, a list of names, never the value: the visitor calls `get` to read the new value.

| Payload of `observe` | Description |
| --- | --- |
| `[path]` or `[path, false]` | Starts observing the path. Starting twice counts as one observation |
| `[path, true]` | Stops observing it. Stopping what is not observed does nothing, and is not an error |

`observe` returns nothing, or `unknown` if no property is at the path, `denied` for a function, which has no value, or `failed` with the message "too many observations" if the space has the maximum number of observations (see [The limits](#the-limits)). A space defined with `PORTAL_SPACE` or `PORTAL_SPACE_FROM` cannot be observed: it returns `unknown` to every `observe`. Through the core, `observe` runs `portal_space_observe(space, observer, path, stop)`, with the visitor's connection as the observer.

A visitor that observes `["limits"]` is notified of a change at `["limits", "high"]`, with that path. A visitor that observes `["limits", "high"]` is notified of a change at `["limits"]`, with that path. Neither is notified of a change at `["celsius"]`.

A change is a `set` that succeeds, or a change that your code reports. The visitor that made the `set` is notified like any other. Values are not compared, so setting the current value again is a change. A `set` that fails changes nothing, and nobody is notified.

A visitor that observes must provide the action `changed`, and reply to each call of it: the space sends a visitor the next notification only after the reply to the last one. A host accepts a visitor's call only while none of its own entries is unacknowledged, so with a notification for every change, a space that changes all the time would never accept a call from that visitor. If the visitor replies with `unknown`, as a visitor without the action `changed` does, or with `gone`, the observations that the notification was for are removed. What any other reply contains is ignored. When a visitor's connection ends, in whatever way, the next `portal_space_notify` removes its observations.

To make a space observable, define it with `PORTAL_SPACE_OBSERVABLE(name, properties...)`, which accepts the same properties as `PORTAL_SPACE`, or with `PORTAL_SPACE_OBSERVABLE_FROM(name, properties)`, which accepts an array of properties, as `PORTAL_SPACE_FROM` does. Each also defines a table of the space's observations, in RAM. Here is the thermostat of [A space](#a-space) as an observable space, with a `nudge` that reports the change it makes:

```c
static const portal_space thermostat; // declared here, so that nudge can report a change in it

// Moves the target up by the given number of degrees, and returns the new target.
static portal_space_value nudge(const portal_space_value *inputs) {
  if (inputs[0].number < 0 || inputs[0].number > high - target) return portal_space_error(.reason = "the target would leave the limits");
  target += inputs[0].number;
  portal_space_changed(&thermostat, "target");
  return portal_space_number(target);
}

PORTAL_SPACE_OBSERVABLE(thermostat,
    NUMBER(.key = "celsius", .at = &celsius, .unit = "°C", .description = "the temperature now"),
    NUMBER(.key = "target", .at = &target, .writable = true, .set = check_target, .unit = "°C"),
    OBJECT(.key = "limits", PROPERTIES(NUMBER(.key = "low", .at = &low, .unit = "°C"), NUMBER(.key = "high", .at = &high, .unit = "°C"))),
    FUNCTION(.key = "nudge", .call = nudge, .description = "moves the target up",
             .input = NUMBER(.unit = "°C", .description = "the degrees to move up by"),
             .output = NUMBER(.unit = "°C", .description = "the new target")),
);
```

A function that reports a change in the space it belongs to needs that space declared before the function. `static const portal_space thermostat;` declares it, and `PORTAL_SPACE_OBSERVABLE` defines it later in the same file.

The library records each `set` that succeeds. Your code reports a change that it makes itself, to one of your variables or in a function, with the names of its path:

```c
celsius = 19;
portal_space_changed(&thermostat, "celsius");
portal_space_changed(&thermostat, "limits", "high");
portal_space_changed_at(&thermostat, NULL, 0); // the space itself, the path []
```

`portal_space_changed(&space, name, ...)` accepts one or more names, and `portal_space_changed_at(&space, names, count)` accepts an array of `count` names, or a `count` of 0 for the space itself. Both return false, and record nothing, if no property is at that path or if the property is a function. Otherwise they return true, also on a space that cannot be observed, where they record nothing. They only record the change, so you can call them anywhere in your code, also in a `.get`, `.set` or `.call`, but, like the core's functions, never from an interrupt.

The notifications are sent by three lines in your loop:

```c
while (portal_next(&core, &arrival, &event)) {
  portal_space_handle_event(&thermostat, &event);
  handle(&event);
}
portal_space_notify(&thermostat, &core);
portal_flush(&core);
```

- `portal_space_handle_event(&space, &event)` receives every event of the core. It reads the replies to the notifications, and ignores every other event. If you omit it, each visitor gets one notification and no more.
- `portal_space_notify(&space, &core)` queues one call of `changed` for each visitor that has changes to be notified of and has replied to its last notification, and removes the observations of every connection that has ended. Call it once per loop iteration, before `portal_flush`, with the core that exposes the space. If a connection's queue has no room for a notification, the changes wait, and a later `portal_space_notify` queues it.
- `portal_flush(&core)` sends the notifications, as it sends every call.

If your loop is `ether_step` from `../ether`, call `portal_space_handle_event` in the callback that you set with `ether_on_event`, and call `portal_space_notify` and then `portal_flush` after each `ether_step`.

The changes recorded since a visitor's last notification are merged into one call of `changed`:

- One change is one call, with its path, however many of the visitor's observations it concerns.
- Two different changes that concern the same observation become a change at the observed path: a visitor that observes `["limits"]` gets one call, with `["limits"]`, for a change at `["limits", "low"]` and one at `["limits", "high"]`.
- Different changes at different observations become a change of the space itself: a visitor that observes `["celsius"]` and `["target"]` gets one call, with `[]`, if both change. It must then read everything that it observes.

## The limits

Through the core, a result is built in the core's own buffer for its next frame, which is free while a call is handled. So a `.get`, `.set` or `.call` must not make the core send, with `portal_close` or `portal_flush`, while it runs. A result that does not fit in one of the core's frames gets the reply `failed`. With the core's default limits, a frame carries a result of about 200 bytes. A schema quickly needs more: if your schema is larger, build your program with a larger frame, such as `-DPORTAL_FRAME_SIZE=1024`.

On its own, a space has no limit other than `PORTAL_SPACE_MAX_INPUTS`: a result is written into the caller's writer. One call keeps `PORTAL_SPACE_MAX_INPUTS` values on the stack, 20 bytes each on a 32-bit processor.

An observable space has at most `PORTAL_SPACE_MAX_OBSERVATIONS` observations at the same time (default: 4), for all its visitors together. Its table, a `portal_space_observations`, takes 16 bytes of RAM per observation on a 32-bit processor: 64 bytes with the default. A notification carries a path of at most `PORTAL_SPACE_PATH_SIZE` bytes of CBOR (default: 64), and a longer path is sent as `[]`, the space itself. `portal_space_notify` keeps a path of that size on the stack. Set both with `-D`, with the same value for every file of the build.

## Testing

```sh
make test   # three programs: spaces on their own, built without portals.c, then spaces and a visitor through the core,
            # then spaces that two visitors observe; then three properties that must not compile
```

Each program prints one line per result and exits with status 1 if a result is wrong. Then `tests/alone.c` is compiled three more times, each time with a property that the compiler must reject, and each rejection prints one line. The tests need a C compiler. The build output goes to `build/`, or to the folder set with `BUILD=`.
