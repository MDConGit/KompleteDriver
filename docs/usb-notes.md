# How the Komplete Audio 6 (Mk1) is controlled over USB

Facts about the device only, from its own USB descriptor, from tests on the device, and from studying how the NI 4.2.0 driver talks to it.
No NI code is included here. MIDI and S/PDIF with real signals are untested.

## Class requests (standard UAC2, sent to audio control interface 0)
| Purpose | Entity | Control | Channel | Values |
|---|---|---|---|---|
| Select clock | 0x2A clock selector | 1 | 0 | 1 = internal, 2 = external S/PDIF |
| Sample rate | 0x28 internal / 0x29 external (read only) | 1 | 0 | 4 bytes, Hz |
| External clock valid | 0x29 | 2 | 0 | 0 = no signal |
| Direct monitoring, master | 0x0C feature unit | 1 (mute) | 0 | 1 = off, 0 = on |
| Direct monitoring to outputs 1/2 | 0x0C | 1 (mute) | 1 | 1 = muted |
| Direct monitoring to outputs 3/4 | 0x0C | 1 (mute) | 3 | 1 = muted |

Rates: 44100, 48000, 88200, 96000.

## Direct monitoring
The source is always inputs 1/2. The order of the requests matters:
- On, or a change of outputs while on: channel 1, then channel 3. The master is **not** written.
- On with no output chosen: master = 0 only.
- Off: master = 1 only, and only if it is on.
- While off, a changed output choice is only remembered.
- Reading: master first; channels 1 and 3 only if it is on.

Holding the button on the device for over a second changes the outputs, so software must re-read them.
Repeated failing changes once locked the device up until it was unplugged. Test one change at a time.

## Vendor request
bmRequestType 0x40, bRequest 0xB2, wValue 1, wIndex 1, no data. Sent on **every power-up (D0 entry)**, sleep included,
with a 1 s timeout and the result ignored. PURPOSE UNKNOWN.

## Clock changes
Interrupt endpoint 0x84 reports changes: bInfo 0, bAttribute 1, control 1 or 2, entity 0x28 or 0x29. NI then reads the
selector. If it is external but not valid, it selects internal. It then reads the rate of the clock in use, and restarts
streaming if that changed.

## MIDI
Plain USB MIDI 1.0 on interface 3: bulk 0x83 in, 0x02 out, cable 0, one port each way. No device-specific commands.

## Converter delay
NI's driver allows about 1367 us at 44.1/48 kHz and 967 us at 88.2/96 kHz. We add it to the input and to the output
latency. The loopback cable shows this is too much at 96 kHz: both directions together take about 1.2 ms, not 1.93.
