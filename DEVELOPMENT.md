# opendeck-plugin-linux-midi Development Manual

## Footprint

The plug-in is one small C program linked only against libc and libasound (about 35 kB stripped).

- A single thread sleeps in `poll()` with no timeout. It wakes only when OpenDeck sends a message or the sequencer has an event. There are no timers and no polling: an idle plug-in uses no CPU at all.
- Port add and remove come from the sequencer's System Announce port. The port list is rebuilt only when that happens.
- Output needs no subscriptions: events are addressed straight to the chosen port. One input subscription is kept per distinct input port, however many keys share it.
- Incoming JSON is parsed in place into a reused arena. Outgoing JSON is written into one reused buffer. Steady-state message handling does not allocate.
- Resident memory is about 3 MB, almost all of it shared libc and libasound pages.

## Logs

OpenDeck writes the plug-in's output to `~/.local/share/opendeck/logs/plugins/com.atmanactive.linuxmidi.sdPlugin.log`. To get every MIDI event and message in it, start OpenDeck with `ODM_DEBUG=1` in the environment.

## Notes

- The sequencer client is called **OpenDeck MIDI**, so it can be recognised in `aconnect -l`.
- Changing the `snd_seq_dummy` port count in the Router reloads the kernel module, and the kernel refuses that while anything is subscribed to a dummy port. That includes this plug-in's inputs. If the Router reports that the module is busy, quit OpenDeck, apply, and start it again.
- A deleted key keeps its input subscription until OpenDeck restarts. OpenDeck does not tell plug-ins whether a key was deleted or only scrolled away.

## Development

```bash
make            # build/com.atmanactive.linuxmidi.sdPlugin
make test       # end-to-end test against real ALSA ports
```

`make test` runs `tests/fake_opendeck.py`, which acts as OpenDeck towards the binary. It drives real sequencer traffic with `aseqsend`/`aseqdump` on Midi Through Port-30 (output) and Port-31 (input). If those ports are in use on your system, pick others with `ODM_TEST_OUT` and `ODM_TEST_IN`.

Source layout:

| File            | Role |
| --------------- | ---- |
| `src/main.c`    | arguments, registration, the `poll()` loop |
| `src/ws.c`      | minimal WebSocket client (RFC 6455) |
| `src/json.c`    | in-place JSON reader and string builder |
| `src/midi.c`    | ALSA sequencer: port snapshot, resolution, subscriptions, send/receive |
| `src/plugin.c`  | key instances, settings, button behaviour, Property Inspector messages |
| `plugin/`       | manifest, icons and Property Inspector (`pi/index.html`) |

To add a button type, add it to `enum button_type` in `src/plugin.c`, parse it in `parse_settings()`, give it a display in `display_state()`, and add an option to *Button type* plus entries in `BEHAVIOURS` and `ICONS` in `plugin/pi/index.html`. Fields that do not apply to the type go in a block the property inspector hides for it, as `midiFields` is for Mackie Control. To add a behaviour, add it to `enum behaviour`, parse its `behaviour` value in `parse_settings()`, handle it in `key_down()`, and list it under its button type in `BEHAVIOURS`.
