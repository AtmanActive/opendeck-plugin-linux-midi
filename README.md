# opendeck-plugin-linux-midi

A Linux-specific [OpenDeck](https://github.com/nekename/OpenDeck) plug-in for sending and receiving MIDI events on StreamDeck hardware.

Each key sends a MIDI event through an ALSA sequencer output MIDI port when pressed, and listens on incoming port so the key follows the state. It works with any sequencer port: hardware interfaces, applications, and the `snd_seq_dummy` "Midi Through" ports managed by [Linux-MIDI-snd_seq_dummy-Router](https://github.com/AtmanActive/Linux-MIDI-snd_seq_dummy-Router), with custom port names shown.



## Install

Build requirements: a C compiler, `make`, `pkg-config` and the ALSA headers (`sudo apt install build-essential pkg-config libasound2-dev`).

```bash
make install
```

then restart OpenDeck. The action appears under **Linux MIDI → MIDI Button**.

`make install` copies the plug-in to `~/.config/opendeck/plugins/`. For the Flatpak build of OpenDeck:

```bash
make install PLUGINS_DIR=~/.var/app/me.amankhanna.opendeck/config/opendeck/plugins
```

`make zip` produces `build/com.atmanactive.linuxmidi.zip` for OpenDeck's *Install from file*.


## Documentation

- [User Manual](USER_MANUAL.md)
- [Development Manual](DEVELOPMENT.md)

## License
MIT


