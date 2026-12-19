// A growable text buffer with just enough JSON writing for the Audiobookshelf
// modules: the sidecar, the session queue and the session upload. Reading goes
// through src/system/core/json.h.
#ifndef ABSJSON_H
#define ABSJSON_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
	char *p;
	size_t len;
	size_t cap;
	bool failed; // an allocation failed; the text is incomplete
} absbuf_t;

void absbuf_init(absbuf_t *b);
void absbuf_free(absbuf_t *b);

// Hands the text to the caller (who frees it) and resets the buffer. NULL if
// any append failed.
char *absbuf_take(absbuf_t *b);

void absbuf_printf(absbuf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Appends `s` as a quoted JSON string, escaping what JSON requires.
void absbuf_json_str(absbuf_t *b, const char *s);

// Appends a number that reads back exactly enough for times in seconds.
void absbuf_json_num(absbuf_t *b, double v);

// Reads a whole file, NUL terminated; NULL if it is missing, unreadable or
// larger than `limit` bytes. The caller frees.
char *abs_read_file(const char *path, size_t limit);

// Writes `text` to `path` through `path`.tmp and a rename.
bool abs_write_file(const char *path, const char *text);

#endif /* ABSJSON_H */
