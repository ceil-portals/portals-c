# Portals over Bluetooth LE: the wire

How the frames of portals travel between a device and a visitor over Bluetooth LE.

## The service

The device has one primary GATT service, `7cbf0001-c9bd-463f-8789-e53d718f0ac1`, with two characteristics:

| Characteristic | UUID | How it is used |
| --- | --- | --- |
| `input` | `7cbf0002-c9bd-463f-8789-e53d718f0ac1` | Write without response. A write with response is taken too. The visitor writes packets to it |
| `output` | `7cbf0003-c9bd-463f-8789-e53d718f0ac1` | Notify. The device sends packets from it. The visitor subscribes before it writes anything |

## Packets

A frame of portals travels as one or more packets. A packet is one write to `input`, or one notification of `output`: one byte, then bytes of the frame, at least one.

A packet is never longer than the connection carries in one write or notification: the ATT MTU less 3, which is 20 until the two sides agree on more. A sender may make its packets smaller than that.

## The first byte of a packet

- Bit `0x80` is LAST: the frame ends with this packet.
- The low seven bits are the packet's PLACE in its frame: 0 for the first packet, one more for each next.

A frame takes at most 128 packets. A frame that fits one packet travels as `0x80`, then the frame.

## Receiving

- A packet with place 0 begins a frame, and a frame that was unfinished before it is dropped.
- Any other packet has to carry the place that is due, in a frame that was begun. If it does not, the unfinished frame is dropped, and packets are passed over until the next place 0.
- A frame longer than the receiver takes is dropped the same way. So is the frame being joined when a packet arrives with no bytes after its first one.
- A packet with LAST hands the frame on, whole.

## Lost frames

Nothing here asks for a lost frame again. The portals core says again what was not confirmed, so each side's loop tells the core when a second passed in which nothing arrived (`portal_tick` in the C library).

## Connections

- One Bluetooth connection is one link of the core. Several portals connections can share it.
- When the Bluetooth connection ends, every portals connection on it is over, with `gone`.
- `who` is 0: this version vouches for nobody.

## Finding the device

A visitor finds the device by the name it advertises, connects, and looks for the service. A device may also advertise the service's UUID.
