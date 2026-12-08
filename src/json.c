#include "json.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK_NODES 128
#define MAX_DEPTH 64

struct jchunk {
	jchunk *next;
	jval nodes[CHUNK_NODES];
};

static jval *node_new(jdoc *d, jtype t)
{
	if (!d->cur || d->used == CHUNK_NODES) {
		jchunk *c = d->cur ? d->cur->next : d->head;
		if (!c) {
			c = malloc(sizeof *c);
			if (!c)
				return NULL;
			c->next = NULL;
			if (d->cur)
				d->cur->next = c;
			else
				d->head = c;
		}
		d->cur = c;
		d->used = 0;
	}
	jval *v = &d->cur->nodes[d->used++];
	v->type = t;
	v->key = NULL;
	v->next = NULL;
	v->u.first = NULL;
	return v;
}

void jdoc_free(jdoc *d)
{
	jchunk *c = d->head;
	while (c) {
		jchunk *n = c->next;
		free(c);
		c = n;
	}
	d->head = d->cur = NULL;
	d->used = 0;
}

typedef struct {
	jdoc *doc;
	char *p, *end;
	int depth;
} parser;

static void skip_ws(parser *ps)
{
	while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r'))
		ps->p++;
}

static int hex4(const char *s, unsigned *out)
{
	unsigned v = 0;
	for (int i = 0; i < 4; i++) {
		char c = s[i];
		v <<= 4;
		if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
		else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
		else return -1;
	}
	*out = v;
	return 0;
}

static char *put_utf8(char *w, unsigned cp)
{
	if (cp < 0x80) {
		*w++ = (char)cp;
	} else if (cp < 0x800) {
		*w++ = (char)(0xC0 | (cp >> 6));
		*w++ = (char)(0x80 | (cp & 0x3F));
	} else if (cp < 0x10000) {
		*w++ = (char)(0xE0 | (cp >> 12));
		*w++ = (char)(0x80 | ((cp >> 6) & 0x3F));
		*w++ = (char)(0x80 | (cp & 0x3F));
	} else {
		*w++ = (char)(0xF0 | (cp >> 18));
		*w++ = (char)(0x80 | ((cp >> 12) & 0x3F));
		*w++ = (char)(0x80 | ((cp >> 6) & 0x3F));
		*w++ = (char)(0x80 | (cp & 0x3F));
	}
	return w;
}

/* p points after the opening quote. Unescapes in place, NUL-terminates. */
static int parse_string(parser *ps, const char **out, size_t *outlen)
{
	char *start = ps->p, *w = ps->p;
	while (ps->p < ps->end) {
		char c = *ps->p++;
		if (c == '"') {
			*outlen = (size_t)(w - start);
			*w = '\0'; /* safe: w <= position of the closing quote */
			*out = start;
			return 0;
		}
		if (c != '\\') {
			*w++ = c;
			continue;
		}
		if (ps->p >= ps->end)
			return -1;
		c = *ps->p++;
		switch (c) {
		case '"': *w++ = '"'; break;
		case '\\': *w++ = '\\'; break;
		case '/': *w++ = '/'; break;
		case 'b': *w++ = '\b'; break;
		case 'f': *w++ = '\f'; break;
		case 'n': *w++ = '\n'; break;
		case 'r': *w++ = '\r'; break;
		case 't': *w++ = '\t'; break;
		case 'u': {
			unsigned cp, lo;
			if (ps->end - ps->p < 4 || hex4(ps->p, &cp))
				return -1;
			ps->p += 4;
			if (cp >= 0xD800 && cp <= 0xDBFF && ps->end - ps->p >= 6 &&
			    ps->p[0] == '\\' && ps->p[1] == 'u' && !hex4(ps->p + 2, &lo) &&
			    lo >= 0xDC00 && lo <= 0xDFFF) {
				cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				ps->p += 6;
			}
			w = put_utf8(w, cp);
			break;
		}
		default:
			return -1;
		}
	}
	return -1;
}

static jval *parse_value(parser *ps);

static jval *parse_container(parser *ps, int is_obj)
{
	if (++ps->depth > MAX_DEPTH)
		return NULL;
	jval *v = node_new(ps->doc, is_obj ? J_OBJ : J_ARR), *last = NULL;
	if (!v)
		return NULL;
	char close = is_obj ? '}' : ']';
	skip_ws(ps);
	if (ps->p < ps->end && *ps->p == close) {
		ps->p++;
		ps->depth--;
		return v;
	}
	for (;;) {
		const char *key = NULL;
		size_t klen;
		skip_ws(ps);
		if (is_obj) {
			if (ps->p >= ps->end || *ps->p != '"')
				return NULL;
			ps->p++;
			if (parse_string(ps, &key, &klen))
				return NULL;
			skip_ws(ps);
			if (ps->p >= ps->end || *ps->p != ':')
				return NULL;
			ps->p++;
		}
		jval *child = parse_value(ps);
		if (!child)
			return NULL;
		child->key = key;
		if (last)
			last->next = child;
		else
			v->u.first = child;
		last = child;
		skip_ws(ps);
		if (ps->p >= ps->end)
			return NULL;
		if (*ps->p == ',') {
			ps->p++;
			continue;
		}
		if (*ps->p == close) {
			ps->p++;
			ps->depth--;
			return v;
		}
		return NULL;
	}
}

static int match_lit(parser *ps, const char *lit)
{
	size_t n = strlen(lit);
	if ((size_t)(ps->end - ps->p) < n || memcmp(ps->p, lit, n))
		return 0;
	ps->p += n;
	return 1;
}

static jval *parse_value(parser *ps)
{
	skip_ws(ps);
	if (ps->p >= ps->end)
		return NULL;
	char c = *ps->p;
	jval *v;
	switch (c) {
	case '{': ps->p++; return parse_container(ps, 1);
	case '[': ps->p++; return parse_container(ps, 0);
	case '"':
		ps->p++;
		v = node_new(ps->doc, J_STR);
		if (!v || parse_string(ps, &v->u.str.s, &v->u.str.len))
			return NULL;
		return v;
	case 't':
		if (!match_lit(ps, "true")) return NULL;
		v = node_new(ps->doc, J_BOOL);
		if (v) v->u.b = 1;
		return v;
	case 'f':
		if (!match_lit(ps, "false")) return NULL;
		v = node_new(ps->doc, J_BOOL);
		if (v) v->u.b = 0;
		return v;
	case 'n':
		if (!match_lit(ps, "null")) return NULL;
		return node_new(ps->doc, J_NULL);
	default: {
		char *e;
		double d = strtod(ps->p, &e);
		if (e == ps->p || e > ps->end)
			return NULL;
		ps->p = e;
		v = node_new(ps->doc, J_NUM);
		if (v) v->u.n = d;
		return v;
	}
	}
}

jval *json_parse(jdoc *doc, char *buf, size_t len)
{
	doc->cur = NULL; /* reuse chunks from the start */
	doc->used = 0;
	buf[len] = '\0'; /* keeps strtod inside the buffer */
	parser ps = { doc, buf, buf + len, 0 };
	jval *root = parse_value(&ps);
	return root;
}

jval *jget(const jval *obj, const char *key)
{
	if (!obj || obj->type != J_OBJ)
		return NULL;
	for (jval *c = obj->u.first; c; c = c->next)
		if (c->key && !strcmp(c->key, key))
			return c;
	return NULL;
}

jval *jpath(const jval *v, ...)
{
	va_list ap;
	va_start(ap, v);
	const char *k;
	while (v && (k = va_arg(ap, const char *)))
		v = jget(v, k);
	va_end(ap);
	return (jval *)v;
}

const char *jstr(const jval *v, const char *def)
{
	return v && v->type == J_STR ? v->u.str.s : def;
}

double jnum(const jval *v, double def)
{
	if (!v)
		return def;
	if (v->type == J_NUM)
		return v->u.n;
	if (v->type == J_BOOL)
		return v->u.b;
	if (v->type == J_STR && v->u.str.len) {
		char *e;
		double d = strtod(v->u.str.s, &e);
		if (e != v->u.str.s)
			return d;
	}
	return def;
}

int jint(const jval *v, int def)
{
	double d = jnum(v, (double)def);
	if (d > 2147483647.0 || d < -2147483648.0)
		return def;
	return (int)d;
}

int jbool(const jval *v, int def)
{
	if (!v)
		return def;
	if (v->type == J_BOOL)
		return v->u.b;
	if (v->type == J_NUM)
		return v->u.n != 0;
	if (v->type == J_STR) {
		const char *s = v->u.str.s;
		if (!strcmp(s, "true") || !strcmp(s, "1") || !strcmp(s, "on"))
			return 1;
		if (!strcmp(s, "false") || !strcmp(s, "0") || !strcmp(s, "off") || !*s)
			return 0;
	}
	return def;
}

/* ---- string builder ---- */

static int sb_grow(sb_t *sb, size_t extra)
{
	size_t need = sb->len + extra + 1;
	if (need <= sb->cap)
		return 0;
	size_t cap = sb->cap ? sb->cap : 256;
	while (cap < need)
		cap *= 2;
	char *nb = realloc(sb->buf, cap);
	if (!nb)
		return -1;
	sb->buf = nb;
	sb->cap = cap;
	return 0;
}

void sb_reset(sb_t *sb)
{
	sb->len = 0;
	if (sb->buf)
		sb->buf[0] = '\0';
}

void sb_putn(sb_t *sb, const char *s, size_t n)
{
	if (sb_grow(sb, n))
		return;
	memcpy(sb->buf + sb->len, s, n);
	sb->len += n;
	sb->buf[sb->len] = '\0';
}

void sb_puts(sb_t *sb, const char *s) { sb_putn(sb, s, strlen(s)); }
void sb_putc(sb_t *sb, char c) { sb_putn(sb, &c, 1); }

void sb_int(sb_t *sb, long v)
{
	char tmp[24], *p = tmp + sizeof tmp;
	unsigned long u = v < 0 ? 0UL - (unsigned long)v : (unsigned long)v;
	do {
		*--p = (char)('0' + u % 10);
		u /= 10;
	} while (u);
	if (v < 0)
		*--p = '-';
	sb_putn(sb, p, (size_t)(tmp + sizeof tmp - p));
}

void sb_jstrn(sb_t *sb, const char *s, size_t n)
{
	static const char hex[] = "0123456789abcdef";
	sb_putc(sb, '"');
	size_t run = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c >= 0x20 && c != '"' && c != '\\')
			continue;
		sb_putn(sb, s + run, i - run);
		run = i + 1;
		char esc[6] = { '\\', 0 };
		size_t el = 2;
		switch (c) {
		case '"': esc[1] = '"'; break;
		case '\\': esc[1] = '\\'; break;
		case '\n': esc[1] = 'n'; break;
		case '\r': esc[1] = 'r'; break;
		case '\t': esc[1] = 't'; break;
		default:
			esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
			esc[4] = hex[c >> 4]; esc[5] = hex[c & 15];
			el = 6;
		}
		sb_putn(sb, esc, el);
	}
	sb_putn(sb, s + run, n - run);
	sb_putc(sb, '"');
}

void sb_jstr(sb_t *sb, const char *s) { sb_jstrn(sb, s ? s : "", s ? strlen(s) : 0); }
