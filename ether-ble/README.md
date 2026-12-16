# The Bluetooth LE ether, in C

An ether, as described in `../ether`, whose medium is Bluetooth LE: it carries the frames of the portals core as packets over a GATT service. It works with any Bluetooth stack that provides three functions, and a port for Zephyr is one such stack.

The wire format, meaning the service and how a frame travels as packets, is defined in [WIRE.md](WIRE.md). The test cases in `conformance/packets.json` show it in use, so that the other end of the wire can test itself against them.

## Over a Bluetooth stack

Add `src/ether-ble.c` to your build with `src/ether.c` from `../ether` and the core's `src/portals.c` and `src/cbor.c`, put the three `src` folders on the include path, and include `ether-ble.h`. It allocates nothing, and contains no part of a Bluetooth stack.

**The service.** The device declares the primary service defined in WIRE.md, with `input` and `output`. `ether-ble.h` has the three UUIDs as strings, `ETHER_BLE_SERVICE`, `ETHER_BLE_INPUT` and `ETHER_BLE_OUTPUT`, and as the 16 bytes that Bluetooth sends, the string's last byte first, as lists for an initialiser: `ETHER_BLE_SERVICE_BYTES` and the other two.

**The three functions.** The stack provides them in a table, and `ether_ble_init` sets up the BLE ether over it at run time. An `ether_ble` with an initialiser would also be stored in flash, almost entirely zeros.

```c
static const ether_ble_stack stack = { room, send, receive };
static ether_ble ble; // all zero, in RAM only
```

| Function | Description |
| --- | --- |
| `room(ble, link)` | Returns the current maximum packet size on the link, the ATT MTU minus 3, or 0 if the link does not exist |
| `send(ble, link, packet, size)` | Sends one packet: a device notifies it from `output`, and a visitor writes it to `input` without response. Returns false if it was not sent |
| `receive(ble, &link, &packet, &size, wait_ms)` | Gets the next item that arrived, waiting at most `wait_ms` for it: a packet on a link, or, with size 0, the end of a link. The packet stays in place until the next call. Returns false if nothing arrived in that time |

A link is the stack's number for one Bluetooth connection, and is never 0. The three functions are called only from inside the ether's own functions, in the thread of the loop that polls it. A stack whose Bluetooth callbacks run in a thread of their own, or in an interrupt, must keep what arrives in a queue for `receive` to read from. The ether's `context` belongs to the stack.

**The ether.** `ether_ble_init` returns an ether as described in `../ether`: you plug it into a core with `ether_plug`, make the core's table with `ETHER_API`, and step it in your loop:

```c
ether *e = ether_ble_init(&ble, &stack);
ether_plug(e, &core, &api);
for (;;) ether_step(e, 1000); // a second of silence: unacknowledged entries are resent
```

Listening is counted. A Bluetooth connection carries frames only for this end, so ids and links are not stored: while anything is listened for, every complete frame that arrives is passed on, and while nothing is, anything that arrives is dropped. When the count returns to 0, the link slots are free again.

An outgoing frame is cut into packets that fit the `room` of its link, and every packet is passed to the stack's `send` before the ether's `send` returns. If the stack's `send` returns false, the rest of the frame is dropped, and the core resends it later. When a link ends, every connection of the core on it ends with `gone` and the message `the Bluetooth connection ended`.

The two functions that cut a frame into packets and join packets into a frame, `ether_ble_cut_next` and `ether_ble_join`, are also available to a stack that needs them.

## The Zephyr port

`zephyr/ether-ble-zephyr.c` is the stack for Zephyr's own Bluetooth, as in the nRF Connect SDK, on a device that visitors connect to. Add it to your build with the BLE ether, the ether and the core, five `.c` files in total, with the `zephyr` folder and the three `src` folders on the include path. It builds with Zephyr 4.3.

It declares the service, `ether_ble_zephyr_service`, and provides your firmware's BLE ether, `ether_ble_zephyr()`, and the core's `random`, which uses `bt_rand`, or the cycle counter if `bt_rand` fails. A firmware needs at least this:

```c
#include "ether-ble-zephyr.h"
#include <zephyr/kernel.h>

static const portal_api api = ETHER_API(portal_anyone, ether_ble_zephyr_random);
static portals_core core;

static void portals_thread(void *a, void *b, void *c) {
  ether *e = ether_ble_zephyr();
  ether_plug(e, &core, &api);
  portal_expose(&core, "lamp", "a lamp", PORTAL_ACTIONS(lamp_actions), NULL);
  for (;;) ether_step(e, 1000);
}
K_THREAD_DEFINE(portals, 4096, portals_thread, NULL, NULL, NULL, 7, 0, 0);
```

Bluetooth's own thread only queues what arrives: each packet written to `input`, and the end of each connection. Everything else happens in the thread that runs the loop, including every call into the core. A link is the connection's index plus one.

The port expects this configuration:

- `CONFIG_BT_PERIPHERAL=y`.
- `ETHER_BLE_MAX_LINKS` at least `CONFIG_BT_MAX_CONN`. A connection that finds no free slot for its link is ignored until a slot is free.
- The longest packet it accepts is `CONFIG_BT_L2CAP_TX_MTU` minus 3.

Enabling Bluetooth and advertising are your firmware's responsibility. A visitor finds the device by the name it advertises.

## The limits

Each is set with `-D` at build time.

| Limit | Default | Description | RAM |
| --- | --- | --- | --- |
| `ETHER_BLE_MAX_LINKS` | 1 | Bluetooth connections served at the same time | `ETHER_BLE_FRAME_SIZE` plus 20 bytes for each |
| `ETHER_BLE_FRAME_SIZE` | 512 | The largest frame accepted from the other side | Once for each link |
| `ETHER_BLE_PACKET_SIZE` | 244 | The largest packet sent | Once |

Measured with `make size` on a Cortex-M33, optimised for size: the BLE ether is 641 bytes of code, and one `ether_ble` takes 812 bytes of RAM with the defaults, 1,344 with two links. The ether in `../ether` adds 336 bytes of code.

The Zephyr port adds one:

| Limit | Default | Description |
| --- | --- | --- |
| `ETHER_BLE_MAX_WAITING` | 8 | Packets that wait for the core's thread |

The port's queue reserves `CONFIG_BT_MAX_CONN` of its slots for the ends of connections, so `ETHER_BLE_MAX_WAITING` must be greater than `CONFIG_BT_MAX_CONN`, or the port fails to compile. One item is `CONFIG_BT_L2CAP_TX_MTU` plus 3 bytes, rounded up to a multiple of 4: 252 bytes with an MTU of 247, and 28 with 23. The port holds the queue's `ETHER_BLE_MAX_WAITING` items, three more items, and one `ether_ble`.

The core's own limits are described in `../core`.

## Limitations

- It does not report the sender's identity: `who` is 0 for every frame.
- Nothing is encrypted, unless your firmware asks its stack for it.
- A frame longer than the other side accepts never arrives. So a visitor must keep its frames no longer than the device's `ETHER_BLE_FRAME_SIZE`.

## Testing

```sh
make test      # three programs under the sanitizers: the packets and the fixture, the BLE ether end to end, the Zephyr port
make fixture   # rewrites conformance/packets.json from the first program's test cases
make size      # code size and RAM of the BLE ether on a Cortex-M33
```

Each program prints one line per test, and exits with status 1 if any test fails. `make test` also fails if `conformance/packets.json` differs from what the first program generates. In the second and the third, each side runs the loop above, one step at a time. The third builds the port against `tests/zephyr`, stubs with the same interfaces as the Zephyr headers that the port includes: this tests the port's logic, not its compatibility with Zephyr.

The tests need a C compiler, and `make size` needs a clang with ARM targets. The build output goes to `build/`, or to the folder set with `BUILD=`.
