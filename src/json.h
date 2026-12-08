/*
 * Minimal JSON reader (in-place, arena backed) and string builder.
 *
 * The reader parses destructively: strings are unescaped inside the input
 * buffer, so no per-string allocation happens. Nodes come from a jdoc arena
 * that keeps its memory between parses; after warm-up a parse allocates
 * nothing.
 */
#ifndef ODM_JSON_H
#define ODM_JSON_H

#include <stddef.h>

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } jtype;

typedef struct jval {
	jtype type;
	const char *key;        /* member name when inside an object, else NULL */
	struct jval *next;      /* next sibling */
	union {
		int b;
		double n;
		struct { const char *s; size_t len; } str;
		struct jval *first; /* first child of array/object */
	} u;
} jval;

typedef struct jchunk jchunk;

typedef struct {
	jchunk *head;    /* first chunk */
	jchunk *cur;     /* chunk being filled */
	size_t used;     /* nodes used in cur */
} jdoc;

/* Parse buf[0..len). buf must have one writable byte after len (for NUL).
 * Returns root or NULL on syntax error. Previous results of doc are invalid. */
jval *json_parse(jdoc *doc, char *buf, size_t len);
void jdoc_free(jdoc *doc);

jval *jget(const jval *obj, const char *key);
/* Path lookup: jpath(root, "payload", "settings", NULL). */
jval *jpath(const jval *v, ...);

const char *jstr(const jval *v, const char *def);
/* Numbers; numeric strings ("12") are accepted too. */
double jnum(const jval *v, double def);
int jint(const jval *v, int def);
/* true/false, numbers (non-zero) and "true"/"1"/"on" strings. */
int jbool(const jval *v, int def);

/* ---- string builder ---- */
typedef struct {
	char *buf;
	size_t len, cap;
} sb_t;

void sb_reset(sb_t *sb);
void sb_putn(sb_t *sb, const char *s, size_t n);
void sb_puts(sb_t *sb, const char *s);
void sb_putc(sb_t *sb, char c);
void sb_int(sb_t *sb, long v);
/* Append s as a quoted, escaped JSON string. */
void sb_jstr(sb_t *sb, const char *s);
void sb_jstrn(sb_t *sb, const char *s, size_t n);

#endif
