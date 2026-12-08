# opendeck-plugin-linux-midi User Manual

## Per-key settings

| Setting      | Values |
| ------------ | ------ |
| MIDI input   | any readable sequencer port, or none |
| MIDI output  | any writable sequencer port, or none |
| Button type  | Mute, Mackie Control Transport |
| Behaviour    | depends on the button type. Mute: *Mute toggle via velocity* (via value, program or bend value for the other event types), or *Mute toggle single value*. Mackie Control Transport: *Default* |
| MCU button   | Mackie Control Transport only: one of the 18 buttons below |
| Icon         | Mute: Speaker (default), Microphone, Headphones, Keyboard, Drums, Guitar, Tape reel. Mackie Control Transport: one per MCU button, defaulting to the chosen button's |
| Channel      | 1–16 |
| Event        | Control Change, Note, Program Change, Pitch Bend |
| Details      | controller / note number; On and Off values (CC value, velocity, program, or bend 0–16383) |
| Inverted     | off (default): MIDI *on* shows the key as muted. On: MIDI *on* shows it as unmuted |

Channel, Event, Details and Inverted apply to Mute keys only.

**Pressing** a Mute key with the toggle behaviour toggles it and sends the On or Off value. A Note with Off velocity 0 is sent as Note Off.

With **Mute toggle single value**, every press sends the On value and the key flips its own state; the receiver is expected to toggle on each message. An incoming On value flips the key the same way, and other values are ignored; there is no Off value. The key and the receiver can drift apart if a message is lost or one of them starts in the other state, and nothing puts them right again: press the key once more. Do not use the same `snd_seq_dummy` port as input and output in this mode: the port echoes each press back, which flips the key straight back.

**Incoming** events on the input port, channel and number update the key. Values equal to On or Off count as such; for CC, Note and Pitch Bend anything else counts as whichever of the two it is nearer to. Note Off and Note On with velocity 0 count as velocity 0. Program changes other than On and Off are ignored.

### Mackie Control Transport

The key acts as one button of a Mackie Control (MCU) surface. Point its output at the port the DAW reads as its Mackie Control input, and its input at the port the DAW sends Mackie Control feedback to.

| MCU button | Note | | MCU button | Note |
| --- | --- | --- | --- | --- |
| Marker | 84 | | Stop | 93 |
| Nudge | 85 | | Play | 94 |
| Cycle | 86 | | Record | 95 |
| Drop | 87 | | Cursor Up | 96 |
| Replace | 88 | | Cursor Down | 97 |
| Click | 89 | | Cursor Left | 98 |
| Solo | 90 | | Cursor Right | 99 |
| Rewind | 91 | | Zoom | 100 |
| Fast Forward | 92 | | Scrub | 101 |

Pressing the key sends Note On with velocity 127 on channel 1, and releasing it sends the same note with velocity 0, as a Mackie Control surface does. The key does not light by itself: it shows active (bright blue) while the DAW has the button's LED on or blinking, and inactive (dark blue) when the DAW turns it off.

### Icons

Each **icon** has two images: for Mute an unmuted (green) and a muted (red, struck through) one, for Mackie Control Transport an inactive (dark blue) and an active (bright blue) one. Choosing one replaces both of the key's images, including a custom image set in OpenDeck; OpenDeck keeps the choice with the profile. To use your own image instead, set it in OpenDeck after choosing the icon.

### All keys

Keys that are not on screen (another page or profile) keep following their input and show the right state when they come back. A key never shown since OpenDeck started begins from the state OpenDeck saved for it.

Ports are saved by address *and* name. If a USB device comes back with a new client number, the key finds it by name. Missing ports reconnect by themselves as soon as they appear.

