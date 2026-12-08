/*
 * Minimal WebSocket client (RFC 6455) for the local OpenDeck connection.
 * Text messages only; handles fragmentation, ping/pong and close.
 */
#ifndef ODM_WS_H
#define ODM_WS_H

#include <stddef.h>

typedef void (*ws_msg_cb)(char *msg, size_t len, void *user);

typedef struct {
	int fd;
	char *rx;          /* raw bytes received, not yet parsed */
	size_t rx_len, rx_cap;
	char *msg;         /* reassembly buffer for fragmented messages */
	size_t msg_len, msg_cap;
	int in_fragment;
} ws_t;

/* Connect to ws://127.0.0.1:port/ and complete the handshake (blocking). */
int ws_connect(ws_t *ws, int port);
/* Send one text message. Returns 0 or -1. */
int ws_send_text(ws_t *ws, const char *data, size_t len);
/* Call when the socket is readable. Dispatches complete messages to cb.
 * Returns 0 to keep going, -1 when the connection is gone. */
int ws_on_readable(ws_t *ws, ws_msg_cb cb, void *user);
void ws_close(ws_t *ws);

#endif
