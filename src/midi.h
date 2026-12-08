/*
 * ALSA sequencer layer: one client, one input port, direct-addressed output.
 *
 * Output needs no subscriptions: events are addressed straight at the chosen
 * port (snd_seq_dummy echoes them to whoever is connected to it). Input
 * ports are subscribed to our port, reference-free: the caller hands in the
 * full wanted set and the difference is applied. Port add/remove arrives as
 * System Announce events, so nothing here ever polls.
 */
#ifndef ODM_MIDI_H
#define ODM_MIDI_H

#include <poll.h>
#include <stddef.h>

/* Sequencer address packed as client << 8 | port; -1 means "none". */
#define ADDR(c, p) (((c) << 8) | (p))
#define ADDR_CLIENT(a) ((a) >> 8)
#define ADDR_PORT(a) ((a) & 0xFF)

enum midi_kind {
	EV_CC = 0, EV_NOTE, EV_PC, EV_PB,
	EV_NOTE_ON, /* send only: Note On even at velocity 0 (Mackie Control release) */
	EV_KIND_COUNT
};

#define PORT_IN 1  /* we can receive from it (readable + subscribable) */
#define PORT_OUT 2 /* we can send to it (writable) */

typedef struct {
	int addr;
	int dir;          /* PORT_IN | PORT_OUT */
	char client[64];  /* client name */
	char name[64];    /* port name, trailing blanks trimmed */
} midi_port;

typedef struct midi midi_t;

/* Channel event callback. val: CC value, note velocity (0 = note off),
 * program number, or pitch bend 0..16383 (8192 = centre). */
typedef void (*midi_event_cb)(void *user, int src, int kind, int ch, int num, int val);

midi_t *midi_open(const char *client_name);
int midi_poll_count(midi_t *m);
int midi_poll_fill(midi_t *m, struct pollfd *pfd, int space);

/* Read every queued event. Returns 1 if the port topology changed (the
 * port snapshot has then already been refreshed), 0 otherwise. */
int midi_drain(midi_t *m, midi_event_cb cb, void *user);

/* Port snapshot, refreshed on topology change. */
const midi_port *midi_ports(midi_t *m, size_t *count);
/* Find the current address of a configured port: by address when it still
 * carries the same name, else by client + port name (a re-plugged USB
 * device gets a new client number), else -1. */
int midi_resolve(midi_t *m, int addr, const char *client, const char *name, int dir);

/* Make the input subscriptions equal to addrs[0..n). force re-issues every
 * subscription (after ports came back, e.g. snd_seq_dummy reload). */
void midi_set_inputs(midi_t *m, const int *addrs, size_t n, int force);

int midi_send(midi_t *m, int dest, int kind, int ch, int num, int val);

int midi_client_id(midi_t *m);

#endif
