#include "midi.h"
#include "log.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct midi {
	snd_seq_t *seq;
	int client;
	int port;
	midi_port *ports;
	size_t nports, ports_cap;
	int *subs; /* currently subscribed input addresses */
	size_t nsubs, subs_cap;
};

static void copy_trim(char *dst, size_t cap, const char *src)
{
	size_t n = strlen(src);
	while (n && (src[n - 1] == ' ' || src[n - 1] == '\t'))
		n--;
	if (n >= cap)
		n = cap - 1;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

static void refresh_ports(midi_t *m)
{
	snd_seq_client_info_t *ci;
	snd_seq_port_info_t *pi;
	snd_seq_client_info_alloca(&ci);
	snd_seq_port_info_alloca(&pi);

	m->nports = 0;
	snd_seq_client_info_set_client(ci, -1);
	while (snd_seq_query_next_client(m->seq, ci) >= 0) {
		int c = snd_seq_client_info_get_client(ci);
		if (c == SND_SEQ_CLIENT_SYSTEM || c == m->client)
			continue;
		snd_seq_port_info_set_client(pi, c);
		snd_seq_port_info_set_port(pi, -1);
		while (snd_seq_query_next_port(m->seq, pi) >= 0) {
			unsigned caps = snd_seq_port_info_get_capability(pi);
			if (caps & SND_SEQ_PORT_CAP_NO_EXPORT)
				continue;
			int dir = 0;
			if ((caps & SND_SEQ_PORT_CAP_READ) && (caps & SND_SEQ_PORT_CAP_SUBS_READ))
				dir |= PORT_IN;
			if (caps & SND_SEQ_PORT_CAP_WRITE)
				dir |= PORT_OUT;
			if (!dir)
				continue;
			if (m->nports == m->ports_cap) {
				size_t nc = m->ports_cap ? m->ports_cap * 2 : 32;
				midi_port *np = realloc(m->ports, nc * sizeof *np);
				if (!np)
					return;
				m->ports = np;
				m->ports_cap = nc;
			}
			midi_port *p = &m->ports[m->nports++];
			p->addr = ADDR(c, snd_seq_port_info_get_port(pi));
			p->dir = dir;
			copy_trim(p->client, sizeof p->client, snd_seq_client_info_get_name(ci));
			copy_trim(p->name, sizeof p->name, snd_seq_port_info_get_name(pi));
		}
	}
	LOG_DEBUG("port snapshot: %zu ports", m->nports);
}

midi_t *midi_open(const char *client_name)
{
	midi_t *m = calloc(1, sizeof *m);
	if (!m)
		return NULL;
	int err = snd_seq_open(&m->seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK);
	if (err < 0) {
		LOG_ERR("cannot open ALSA sequencer: %s", snd_strerror(err));
		free(m);
		return NULL;
	}
	snd_seq_set_client_name(m->seq, client_name);
	m->client = snd_seq_client_id(m->seq);
	m->port = snd_seq_create_simple_port(m->seq, client_name,
					     SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
					     SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
	if (m->port < 0) {
		LOG_ERR("cannot create sequencer port: %s", snd_strerror(m->port));
		snd_seq_close(m->seq);
		free(m);
		return NULL;
	}
	err = snd_seq_connect_from(m->seq, m->port, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
	if (err < 0)
		LOG_ERR("cannot watch port announcements (hot-plug disabled): %s", snd_strerror(err));
	refresh_ports(m);
	LOG_INFO("ALSA sequencer client %d:%d", m->client, m->port);
	return m;
}

int midi_client_id(midi_t *m) { return m ? m->client : -1; }

int midi_poll_count(midi_t *m)
{
	return m ? snd_seq_poll_descriptors_count(m->seq, POLLIN) : 0;
}

int midi_poll_fill(midi_t *m, struct pollfd *pfd, int space)
{
	return m ? snd_seq_poll_descriptors(m->seq, pfd, (unsigned)space, POLLIN) : 0;
}

int midi_drain(midi_t *m, midi_event_cb cb, void *user)
{
	int topology = 0;
	snd_seq_event_t *ev;
	for (;;) {
		int r = snd_seq_event_input(m->seq, &ev);
		if (r == -EAGAIN)
			break;
		if (r == -ENOSPC) {
			LOG_ERR("sequencer input overrun, events lost");
			continue;
		}
		if (r < 0 || !ev)
			break;
		int src = ADDR(ev->source.client, ev->source.port);
		switch (ev->type) {
		case SND_SEQ_EVENT_CONTROLLER:
			cb(user, src, EV_CC, ev->data.control.channel, (int)ev->data.control.param, ev->data.control.value);
			break;
		case SND_SEQ_EVENT_NOTEON:
			cb(user, src, EV_NOTE, ev->data.note.channel, ev->data.note.note, ev->data.note.velocity);
			break;
		case SND_SEQ_EVENT_NOTEOFF:
			cb(user, src, EV_NOTE, ev->data.note.channel, ev->data.note.note, 0);
			break;
		case SND_SEQ_EVENT_PGMCHANGE:
			cb(user, src, EV_PC, ev->data.control.channel, 0, ev->data.control.value);
			break;
		case SND_SEQ_EVENT_PITCHBEND:
			cb(user, src, EV_PB, ev->data.control.channel, 0, ev->data.control.value + 8192);
			break;
		case SND_SEQ_EVENT_CLIENT_START:
		case SND_SEQ_EVENT_CLIENT_EXIT:
		case SND_SEQ_EVENT_CLIENT_CHANGE:
		case SND_SEQ_EVENT_PORT_START:
		case SND_SEQ_EVENT_PORT_EXIT:
		case SND_SEQ_EVENT_PORT_CHANGE:
			/* PORT_(UN)SUBSCRIBED is deliberately ignored: our own
			 * subscriptions announce themselves too. */
			topology = 1;
			break;
		default:
			break;
		}
	}
	if (topology)
		refresh_ports(m);
	return topology;
}

const midi_port *midi_ports(midi_t *m, size_t *count)
{
	if (!m) {
		*count = 0;
		return NULL;
	}
	*count = m->nports;
	return m->ports;
}

int midi_resolve(midi_t *m, int addr, const char *client, const char *name, int dir)
{
	if (!m)
		return -1;
	int have_name = name && *name;
	if (addr >= 0)
		for (size_t i = 0; i < m->nports; i++) {
			const midi_port *p = &m->ports[i];
			if (p->addr != addr)
				continue;
			if ((p->dir & dir) && (!have_name || !strcmp(p->name, name)))
				return addr;
			break; /* something else lives there now: look it up by name */
		}
	if (!have_name)
		return -1;
	int fallback = -1;
	for (size_t i = 0; i < m->nports; i++) {
		const midi_port *p = &m->ports[i];
		if (!(p->dir & dir) || strcmp(p->name, name))
			continue;
		if (!client || !*client || !strcmp(p->client, client))
			return p->addr;
		if (fallback < 0)
			fallback = p->addr;
	}
	return fallback;
}

static int contains(const int *a, size_t n, int v)
{
	for (size_t i = 0; i < n; i++)
		if (a[i] == v)
			return 1;
	return 0;
}

void midi_set_inputs(midi_t *m, const int *addrs, size_t n, int force)
{
	if (!m)
		return;
	for (size_t i = 0; i < m->nsubs; i++)
		if (!contains(addrs, n, m->subs[i])) {
			int a = m->subs[i];
			snd_seq_disconnect_from(m->seq, m->port, ADDR_CLIENT(a), ADDR_PORT(a));
			LOG_DEBUG("unsubscribed %d:%d", ADDR_CLIENT(a), ADDR_PORT(a));
		}
	if (n > m->subs_cap) {
		int *ns = realloc(m->subs, n * sizeof *ns);
		if (!ns)
			return;
		m->subs = ns;
		m->subs_cap = n;
	}
	for (size_t i = 0; i < n; i++) {
		int a = addrs[i];
		if (!force && contains(m->subs, m->nsubs, a))
			continue;
		int err = snd_seq_connect_from(m->seq, m->port, ADDR_CLIENT(a), ADDR_PORT(a));
		if (err < 0 && err != -EBUSY)
			LOG_ERR("cannot subscribe to %d:%d: %s", ADDR_CLIENT(a), ADDR_PORT(a), snd_strerror(err));
		else if (err == 0)
			LOG_DEBUG("subscribed %d:%d", ADDR_CLIENT(a), ADDR_PORT(a));
	}
	/* Replaced only now: the loop above compared against the old set. */
	memcpy(m->subs, addrs, n * sizeof *addrs);
	m->nsubs = n;
}

int midi_send(midi_t *m, int dest, int kind, int ch, int num, int val)
{
	if (!m || dest < 0)
		return -1;
	snd_seq_event_t ev;
	snd_seq_ev_clear(&ev);
	snd_seq_ev_set_source(&ev, m->port);
	snd_seq_ev_set_dest(&ev, ADDR_CLIENT(dest), ADDR_PORT(dest));
	snd_seq_ev_set_direct(&ev);
	switch (kind) {
	case EV_CC:
		snd_seq_ev_set_controller(&ev, ch, num, val);
		break;
	case EV_NOTE:
		if (val > 0)
			snd_seq_ev_set_noteon(&ev, ch, num, val);
		else
			snd_seq_ev_set_noteoff(&ev, ch, num, 0);
		break;
	case EV_NOTE_ON:
		snd_seq_ev_set_noteon(&ev, ch, num, val);
		break;
	case EV_PC:
		snd_seq_ev_set_pgmchange(&ev, ch, val);
		break;
	case EV_PB:
		snd_seq_ev_set_pitchbend(&ev, ch, val - 8192);
		break;
	default:
		return -1;
	}
	int err = snd_seq_event_output_direct(m->seq, &ev);
	if (err < 0) {
		LOG_ERR("send to %d:%d failed: %s", ADDR_CLIENT(dest), ADDR_PORT(dest), snd_strerror(err));
		return -1;
	}
	return 0;
}
