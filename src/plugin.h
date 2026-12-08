#ifndef ODM_PLUGIN_H
#define ODM_PLUGIN_H

#include "json.h"
#include "midi.h"
#include "ws.h"

#define ACTION_UUID "com.atmanactive.linuxmidi.button"

void plugin_init(ws_t *ws, midi_t *midi);
/* One parsed message from OpenDeck. */
void plugin_on_message(const jval *msg);
/* One channel event from the sequencer (signature of midi_event_cb). */
void plugin_on_midi(void *user, int src, int kind, int ch, int num, int val);
/* Ports appeared or disappeared. */
void plugin_on_topology(void);

#endif
