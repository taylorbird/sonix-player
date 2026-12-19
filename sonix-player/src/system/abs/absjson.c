#include "absjson.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void absbuf_init(absbuf_t *b) { memset(b, 0, sizeof(*b)); }

void absbuf_free(absbuf_t *b) {
	free(b->p);
	absbuf_init(b);
}

char *absbuf_take(absbuf_t *b) {
	char *out = b->failed ? NULL : b->p;
	if (!out) {
		free(b->p);
	}
	absbuf_init(b);
	return out;
}

static bool reserve(absbuf_t *b, size_t extra) {
	if (b->failed) {
		return false;
	}
	size_t need = b->len + extra + 1;
	if (need <= b->cap) {
		return true;
	}
	size_t cap = b->cap ? b->cap : 256;
	while (cap < need) {
		cap *= 2;
	}
	char *p = realloc(b->p, cap);
	if (!p) {
		b->failed = true;
		return false;
	}
	b->p = p;
	b->cap = cap;
	return true;
}

void absbuf_printf(absbuf_t *b, const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0 || !reserve(b, (size_t)n)) {
		b->failed = true;
		return;
	}
	va_start(ap, fmt);
	vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap);
	va_end(ap);
	b->len += (size_t)n;
}

void absbuf_json_str(absbuf_t *b, const char *s) {
	absbuf_printf(b, "\"");
	for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c; c++) {
		switch (*c) {
		case '"':
			absbuf_printf(b, "\\\"");
			break;
		case '\\':
			absbuf_printf(b, "\\\\");
			break;
		case '\n':
			absbuf_printf(b, "\\n");
			break;
		case '\r':
			absbuf_printf(b, "\\r");
			break;
		case '\t':
			absbuf_printf(b, "\\t");
			break;
		default:
			if (*c < 0x20) {
				absbuf_printf(b, "\\u%04x", *c);
			} else {
				absbuf_printf(b, "%c", *c);
			}
		}
	}
	absbuf_printf(b, "\"");
}

char *abs_read_file(const char *path, size_t limit) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	char *buf = NULL;
	if (fseek(f, 0, SEEK_END) == 0) {
		long n = ftell(f);
		if (n >= 0 && (size_t)n <= limit && fseek(f, 0, SEEK_SET) == 0) {
			buf = malloc((size_t)n + 1);
			if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) {
				buf[n] = '\0';
			} else {
				free(buf);
				buf = NULL;
			}
		}
	}
	fclose(f);
	return buf;
}

bool abs_write_file(const char *path, const char *text) {
	char tmp[1024];
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
		return false;
	}
	FILE *f = fopen(tmp, "wb");
	if (!f) {
		return false;
	}
	size_t len = strlen(text);
	bool ok = fwrite(text, 1, len, f) == len;
	// fflush + fclose rather than fsync: the card is FAT/exFAT and the rename
	// is what keeps a half-written file from replacing a good one.
	ok = fflush(f) == 0 && ok;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(tmp, path) != 0) {
		remove(tmp);
		return false;
	}
	return true;
}

void absbuf_json_num(absbuf_t *b, double v) {
	if (!isfinite(v)) {
		v = 0;
	}
	// Millisecond precision is all a position needs, and %.3f never prints an
	// exponent, which keeps the text simple for any reader.
	absbuf_printf(b, "%.3f", v);
}
