# The Bluetooth LE ether, in C

An ether of `../ether` whose medium is Bluetooth LE: it carries the frames of the portals core as packets over a GATT service. It works over any Bluetooth stack that gives it three functions, and a port for Zephyr is one such stack.

The wire, the service and how a frame travels as packets, is stated in [WIRE.md](WIRE.md). The cases in `conformance/packets.json` show it at work, for the other end of the wire to check itself against.

## Over a Bluetooth stack

Add `src/ether-ble.c` to the build with `src/ether.c` of `../ether` and the core's `src/portals.c` and `src/cbor.c`, put the three `src` folders on the include path, and include `ether-ble.h`. It allocates nothing, and nothing of a Bluetooth stack is in it.

**The service.** The device declares the primary service of WIRE.md, with `input` and `output`. `ether-ble.h` has the three UUIDs as text, `ETHER_BLE_SERVICE`, `ETHER_BLE_INPUT` and `ETHER_BLE_OUTPUT`, and as the 16 bytes Bluetooth sends, the text's last byte first, as lists for an initialiser: `ETHER_BLE_SERVICE_BYTES` and the other two.

**The three functions.** The stack gives them in a table, and the BLE ether is made over it at run time with `ether_ble_init`. An `ether_ble` started with an initialiser would be stored in flash as well, nearly all zeros.

```c
static const ether_ble_stack stack = { room, send, receive };
static ether_ble ble; // all zero, in RAM only
```

| Function | What it does |
| --- | --- |
| `room(ble, link)` | The most bytes one packet may have on the link now: the ATT MTU less 3. 0: the link is not there |
| `send(ble, link, packet, size)` | Sends one packet: a device notifies it from `output`, a visitor writes it to `input` without response. False: it was not sent |
| `receive(ble, &link, &packet, &size, wait_ms)` | The next thing that arrived, waiting at most `wait_ms` for it: a packet on a link, or, with size 0, the end of a link. The packet stays where it is until the next call. False: nothing came in that time |

A link is the stack's number for one Bluetooth connection, and is never 0. The three are called only from inside the ether's own functions, in the thread of the loop that polls it. A stack whose Bluetooth calls back from a thread of its own, or from an interrupt, keeps what arrives in a queue for `receive` to take from. The ether's `context` is the stack's own.

**The ether.** What `ether_ble_init` returns is an ether as `../ether` says: it is plugged into a core with `ether_plug`, the core's table is made with `ETHER_API`, and the loop steps it:

```c
ether *e = ether_ble_init(&ble, &stack);
ether_plug(e, &core, &api);
for (;;) ether_step(e, 1000); // a second of silence: what is not confirmed is said again
```

Listening is counted. A Bluetooth connection carries frames for this end alone, so an id and a link are not kept: while anything is listened for, every whole frame that arrives is handed on, and while nothing is, what arrives is dropped. When the count comes back to 0, the places of the links are free again.

A frame leaves cut to the room its link has, and every packet of it is handed to the stack's `send` before the ether's `send` returns. When the stack's `send` answers false, the rest of the frame is given up, and the core says it again later. When a link ends, every connection of the core on it ends with `gone` and the message `the Bluetooth connection ended`.

The two functions that cut a frame into packets and join packets into a frame, `ether_ble_cut_next` and `ether_ble_join`, are there for a stack that wants them.

## The Zephyr port

`zephyr/ether-ble-zephyr.c` is the stack for Zephyr's own Bluetooth, as in the nRF Connect SDK, on a device that visitors connect to. Add it to the build with the BLE ether, the ether and the core, the five `.c` files in all, with the `zephyr` folder and the three `src` folders on the include path. It builds with Zephyr 4.3.

It declares the service, `ether_ble_zephyr_service`, and gives the firmware its BLE ether, `ether_ble_zephyr()`, and the core's `random`, from `bt_rand`, or from the clock's count when `bt_rand` fails. A firmware needs this much:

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

Bluetooth's own thread only queues what arrives: each packet written to `input`, and the end of each connection. Everything else happens in the thread that runs the loop, every call of the core too. A link is the connection's index plus one.

What it expects of the configuration:

- `CONFIG_BT_PERIPHERAL=y`.
- `ETHER_BLE_MAX_LINKS` not under `CONFIG_BT_MAX_CONN`. A connection that finds no place for its link is not heard until a place is free.
- The longest packet it takes is `CONFIG_BT_L2CAP_TX_MTU` less 3.

Enabling Bluetooth and advertising are the firmware's. A visitor finds the device by the name it advertises.

## The limits

Each is set with `-D` at build time.

| Limit | Default | What it bounds | RAM |
| --- | --- | --- | --- |
| `ETHER_BLE_MAX_LINKS` | 1 | Bluetooth connections served at once | `ETHER_BLE_FRAME_SIZE` and 20 bytes for each |
| `ETHER_BLE_FRAME_SIZE` | 512 | The largest frame taken from the other side | Once for each link |
| `ETHER_BLE_PACKET_SIZE` | 244 | The largest packet sent | Once |

Measured with `make size` on a Cortex-M33, optimised for size: the BLE ether is 641 bytes of code, and one `ether_ble` takes 812 bytes of RAM at the defaults, 1,344 with two links. The ether of `../ether` adds 336 bytes of code.

The Zephyr port adds one:

| Limit | Default | What it bounds |
| --- | --- | --- |
| `ETHER_BLE_MAX_WAITING` | 8 | Packets that wait for the core's thread |

The port's queue keeps `CONFIG_BT_MAX_CONN` of its places for the ends of connections, so `ETHER_BLE_MAX_WAITING` has to be above it, or the port does not build. One item is `CONFIG_BT_L2CAP_TX_MTU` and 3 bytes, rounded up to a multiple of 4: 252 bytes with an MTU of 247, and 28 with 23. The port holds the queue's `ETHER_BLE_MAX_WAITING` items, three items more, and one `ether_ble`.

The core's own limits are in `../core`.

## What it does not do

- It vouches for nobody: `who` is 0 for every frame.
- Nothing is encrypted, unless the firmware asks its stack for it.
- A frame longer than the other side takes never arrives. So a visitor keeps its frames under the device's `ETHER_BLE_FRAME_SIZE`.

## Check it

```sh
make test      # three programs under the memory checkers: the packets and the fixture, the BLE ether end to end, the Zephyr port
make fixture   # writes conformance/packets.json again, from the first program's cases
make size      # code size and RAM of the BLE ether on a Cortex-M33
```

Each program prints one line for each thing it checked, and exits 1 when one is not right. `make test` also fails when `conformance/packets.json` is not what the first program makes. In the second and the third, each side runs the loop above, a step at a time. The third builds the port against `tests/zephyr`, stand-ins with the shapes of the Zephyr headers the port includes: that shows the port's logic, not that it fits Zephyr.

It needs a C compiler, and `make size` a clang that has ARM targets. The built files go to `build/`, or to the folder named with `BUILD=`.
