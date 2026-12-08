/*
 * OpenDeck Linux MIDI plugin.
 *
 * Single thread, fully event driven: the process sleeps in poll() with no
 * timeout until OpenDeck sends a message or the ALSA sequencer has an event
 * (MIDI input or a port appearing/disappearing). There are no timers.
 *
 * Launched by OpenDeck as:
 *   <binary> -port N -pluginUUID UUID -registerEvent registerPlugin -info JSON
 */
#include "json.h"
#include "log.h"
#include "midi.h"
#include "plugin.h"
#include "ws.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FDS 8

int odm_debug;
static jdoc g_doc;

static void on_ws_message(char *msg, size_t len, void *user)
{
	(void)user;
	jval *root = json_parse(&g_doc, msg, len);
	if (!root) {
		LOG_ERR("unparseable message from OpenDeck (%zu bytes)", len);
		return;
	}
	plugin_on_message(root);
}

int main(int argc, char **argv)
{
	int port = 0;
	const char *uuid = NULL, *reg = "registerPlugin";
	for (int i = 1; i + 1 < argc; i += 2) {
		if (!strcmp(argv[i], "-port"))
			port = atoi(argv[i + 1]);
		else if (!strcmp(argv[i], "-pluginUUID"))
			uuid = argv[i + 1];
		else if (!strcmp(argv[i], "-registerEvent"))
			reg = argv[i + 1];
	}
	const char *dbg = getenv("ODM_DEBUG");
	odm_debug = dbg && *dbg && strcmp(dbg, "0");
	if (port <= 0 || !uuid) {
		LOG_ERR("usage: %s -port N -pluginUUID UUID -registerEvent EVENT -info JSON", argv[0]);
		return 2;
	}
	signal(SIGPIPE, SIG_IGN);

	/* Without a sequencer the plugin still registers, so keys show an
	 * alert instead of OpenDeck reporting a crashed plugin. */
	midi_t *midi = midi_open("OpenDeck MIDI");

	ws_t ws;
	if (ws_connect(&ws, port)) {
		LOG_ERR("cannot connect to OpenDeck on port %d", port);
		return 1;
	}
	plugin_init(&ws, midi);

	sb_t sb = { 0 };
	sb_puts(&sb, "{\"event\":");
	sb_jstr(&sb, reg);
	sb_puts(&sb, ",\"uuid\":");
	sb_jstr(&sb, uuid);
	sb_putc(&sb, '}');
	if (ws_send_text(&ws, sb.buf, sb.len)) {
		LOG_ERR("registration failed");
		return 1;
	}
	free(sb.buf);
	LOG_INFO("registered as %s", uuid);

	struct pollfd pfd[MAX_FDS];
	pfd[0].fd = ws.fd;
	pfd[0].events = POLLIN;
	int nmidi = midi_poll_fill(midi, pfd + 1, MAX_FDS - 1);
	if (nmidi < 0)
		nmidi = 0;

	for (;;) {
		int r = poll(pfd, (nfds_t)(1 + nmidi), -1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			LOG_ERR("poll failed");
			return 1;
		}
		if (pfd[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			if (ws_on_readable(&ws, on_ws_message, NULL)) {
				LOG_INFO("OpenDeck closed the connection, exiting");
				ws_close(&ws);
				return 0;
			}
		}
		int midi_ready = 0;
		for (int i = 1; i <= nmidi; i++)
			if (pfd[i].revents)
				midi_ready = 1;
		if (midi_ready && midi_drain(midi, plugin_on_midi, NULL))
			plugin_on_topology();
	}
}
