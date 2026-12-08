#include "ws.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#define MAX_MESSAGE (16u << 20) /* refuse absurd frames instead of allocating */

static int grow(char **buf, size_t *cap, size_t need)
{
	if (need <= *cap)
		return 0;
	size_t c = *cap ? *cap : 8192;
	while (c < need)
		c *= 2;
	char *n = realloc(*buf, c);
	if (!n)
		return -1;
	*buf = n;
	*cap = c;
	return 0;
}

static int write_all_v(int fd, struct iovec *iov, int cnt)
{
	while (cnt > 0) {
		ssize_t n = writev(fd, iov, cnt);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		while (cnt > 0 && (size_t)n >= iov->iov_len) {
			n -= (ssize_t)iov->iov_len;
			iov++;
			cnt--;
		}
		if (cnt > 0) {
			iov->iov_base = (char *)iov->iov_base + n;
			iov->iov_len -= (size_t)n;
		}
	}
	return 0;
}

static void base64(const unsigned char *in, size_t n, char *out)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t i;
	for (i = 0; i + 2 < n; i += 3) {
		unsigned v = (unsigned)in[i] << 16 | (unsigned)in[i + 1] << 8 | in[i + 2];
		*out++ = t[v >> 18];
		*out++ = t[(v >> 12) & 63];
		*out++ = t[(v >> 6) & 63];
		*out++ = t[v & 63];
	}
	if (i < n) {
		unsigned v = (unsigned)in[i] << 16 | (i + 1 < n ? (unsigned)in[i + 1] << 8 : 0);
		*out++ = t[v >> 18];
		*out++ = t[(v >> 12) & 63];
		*out++ = i + 1 < n ? t[(v >> 6) & 63] : '=';
		*out++ = '=';
	}
	*out = '\0';
}

int ws_connect(ws_t *ws, int port)
{
	memset(ws, 0, sizeof *ws);
	ws->fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (ws->fd < 0)
		return -1;
	struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (connect(ws->fd, (struct sockaddr *)&sa, sizeof sa) < 0)
		goto fail;
	int one = 1;
	setsockopt(ws->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

	unsigned char nonce[16];
	if (getrandom(nonce, sizeof nonce, 0) != (ssize_t)sizeof nonce)
		for (size_t i = 0; i < sizeof nonce; i++)
			nonce[i] = (unsigned char)(rand() ^ (int)i);
	char key[25];
	base64(nonce, sizeof nonce, key);

	char req[256];
	int n = snprintf(req, sizeof req,
			 "GET / HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\n"
			 "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
			 port, key);
	struct iovec iov = { req, (size_t)n };
	if (write_all_v(ws->fd, &iov, 1))
		goto fail;

	/* Read the response headers; anything after them is frame data. */
	if (grow(&ws->rx, &ws->rx_cap, 8192))
		goto fail;
	for (;;) {
		ssize_t r = recv(ws->fd, ws->rx + ws->rx_len, ws->rx_cap - ws->rx_len - 1, 0);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			goto fail;
		}
		ws->rx_len += (size_t)r;
		ws->rx[ws->rx_len] = '\0';
		char *end = strstr(ws->rx, "\r\n\r\n");
		if (end) {
			if (strncmp(ws->rx, "HTTP/1.1 101", 12)) {
				fprintf(stderr, "websocket: handshake refused: %.40s\n", ws->rx);
				goto fail;
			}
			size_t hdr = (size_t)(end + 4 - ws->rx);
			memmove(ws->rx, ws->rx + hdr, ws->rx_len - hdr);
			ws->rx_len -= hdr;
			return 0;
		}
		if (ws->rx_len + 1 >= ws->rx_cap)
			goto fail; /* headers larger than 8 KiB: not a server we know */
	}
fail:
	close(ws->fd);
	ws->fd = -1;
	return -1;
}

static int send_frame(ws_t *ws, int opcode, const char *data, size_t len)
{
	/* Client frames must be masked. A zero masking key is a valid key and
	 * leaves the payload unchanged, so the payload is sent straight from the
	 * caller's buffer without a copy. Masking exists to protect browsers
	 * talking through proxies; this is a loopback connection to OpenDeck. */
	unsigned char hdr[14];
	size_t h = 0;
	hdr[h++] = (unsigned char)(0x80 | opcode);
	if (len < 126) {
		hdr[h++] = (unsigned char)(0x80 | len);
	} else if (len < 65536) {
		hdr[h++] = 0x80 | 126;
		hdr[h++] = (unsigned char)(len >> 8);
		hdr[h++] = (unsigned char)len;
	} else {
		hdr[h++] = 0x80 | 127;
		for (int i = 7; i >= 0; i--)
			hdr[h++] = (unsigned char)((uint64_t)len >> (i * 8));
	}
	memset(hdr + h, 0, 4);
	h += 4;
	struct iovec iov[2] = { { hdr, h }, { (void *)data, len } };
	return write_all_v(ws->fd, iov, len ? 2 : 1);
}

void ws_close(ws_t *ws)
{
	if (ws->fd >= 0)
		close(ws->fd);
	free(ws->rx);
	free(ws->msg);
	memset(ws, 0, sizeof *ws);
	ws->fd = -1;
}

int ws_send_text(ws_t *ws, const char *data, size_t len)
{
	return send_frame(ws, 0x1, data, len);
}

/* Deliver payload p[0..len) whose following byte may be overwritten
 * temporarily (the JSON parser NUL-terminates its input). */
static void deliver(char *p, size_t len, ws_msg_cb cb, void *user)
{
	char saved = p[len];
	cb(p, len, user);
	p[len] = saved;
}

int ws_on_readable(ws_t *ws, ws_msg_cb cb, void *user)
{
	if (ws->rx_cap - ws->rx_len < 4096 && grow(&ws->rx, &ws->rx_cap, ws->rx_len + 4096 + 1))
		return -1;
	ssize_t r = recv(ws->fd, ws->rx + ws->rx_len, ws->rx_cap - ws->rx_len - 1, MSG_DONTWAIT);
	if (r == 0)
		return -1;
	if (r < 0)
		return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
	ws->rx_len += (size_t)r;

	size_t off = 0;
	while (ws->rx_len - off >= 2) {
		unsigned char *f = (unsigned char *)ws->rx + off;
		size_t avail = ws->rx_len - off;
		int fin = f[0] & 0x80, op = f[0] & 0x0F, masked = f[1] & 0x80;
		uint64_t plen = f[1] & 0x7F;
		size_t h = 2;
		if (plen == 126) {
			if (avail < 4)
				break;
			plen = (uint64_t)f[2] << 8 | f[3];
			h = 4;
		} else if (plen == 127) {
			if (avail < 10)
				break;
			plen = 0;
			for (int i = 0; i < 8; i++)
				plen = plen << 8 | f[2 + i];
			h = 10;
		}
		if (plen > MAX_MESSAGE)
			return -1;
		size_t mh = masked ? 4 : 0;
		if (avail < h + mh + plen) {
			/* incomplete frame: make sure the buffer can hold all of it */
			if (grow(&ws->rx, &ws->rx_cap, ws->rx_len - off + h + mh + plen + 4096))
				return -1;
			break;
		}
		char *p = (char *)f + h + mh;
		if (masked)
			for (uint64_t i = 0; i < plen; i++)
				p[i] ^= (char)f[h + (i & 3)];
		off += h + mh + plen;

		switch (op) {
		case 0x0: /* continuation */
		case 0x1: /* text */
		case 0x2: /* binary: reassembled but not delivered */
			if (op == 0x1 && fin && !ws->in_fragment) {
				deliver(p, plen, cb, user);
				break;
			}
			if (op != 0x0) {
				ws->in_fragment = op;
				ws->msg_len = 0;
			} else if (!ws->in_fragment) {
				break; /* stray continuation */
			}
			if (ws->msg_len + plen > MAX_MESSAGE ||
			    grow(&ws->msg, &ws->msg_cap, ws->msg_len + plen + 1))
				return -1;
			memcpy(ws->msg + ws->msg_len, p, plen);
			ws->msg_len += plen;
			if (fin) {
				if (ws->in_fragment == 0x1)
					deliver(ws->msg, ws->msg_len, cb, user);
				ws->in_fragment = 0;
				ws->msg_len = 0;
			}
			break;
		case 0x8: /* close */
			send_frame(ws, 0x8, p, plen >= 2 ? 2 : 0);
			return -1;
		case 0x9: /* ping */
			if (send_frame(ws, 0xA, p, plen))
				return -1;
			break;
		default: /* pong and reserved opcodes */
			break;
		}
	}
	if (off) {
		memmove(ws->rx, ws->rx + off, ws->rx_len - off);
		ws->rx_len -= off;
	}
	return 0;
}
