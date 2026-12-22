// Requests to an Audiobookshelf server. Blocking: call from a worker thread,
// never the LVGL thread. Every call authenticates with an API key sent as a
// bearer token (server v2.26.0 or newer).
#ifndef ABSAPI_H
#define ABSAPI_H

#include <stdbool.h>
#include <stddef.h>

#include "src/system/abs/absparse.h"
#include "src/system/abs/abssession.h"

typedef struct {
	char server[256]; // e.g. "https://abs.example.org", no trailing slash
	char key[1024];
} absapi_conn_t;

typedef enum {
	ABSAPI_OK = 0,
	ABSAPI_NOT_FOUND, // 404
	ABSAPI_AUTH,	  // 401/403: the key is wrong, revoked or expired
	ABSAPI_REFUSED,	  // any other 4xx, or a reply that does not parse
	ABSAPI_RETRY,	  // no connection, timeout, TLS failure, 5xx
} absapi_result_t;

// Fills a connection, trimming whitespace from both values and any trailing
// slash from the server. False when either is empty or too long.
bool absapi_conn_init(absapi_conn_t *c, const char *server, const char *key);

// The last failure on this thread, for display: the server's error text or
// the HTTP/TLS reason. Empty when there is nothing useful to say.
const char *absapi_last_error(void);

// True while any request is in flight (keeps Wi-Fi up; see power.c).
bool absapi_busy(void);

// GET /api/me: checks the key. `username` may be NULL.
absapi_result_t absapi_me(const absapi_conn_t *c, char *username, size_t size);

absapi_result_t absapi_libraries(const absapi_conn_t *c, abs_library_t *out, int max, int *count);

// One page (0-based) of a library, sorted by title. `out` must hold
// `per_page` entries.
absapi_result_t absapi_items_page(const absapi_conn_t *c, const char *library_id, int page, int per_page, abs_item_summary_t *out, int *count, int *total);

absapi_result_t absapi_item(const absapi_conn_t *c, const char *item_id, abs_book_t *out);

// ABSAPI_NOT_FOUND (with out->found false) when the user has no progress yet.
absapi_result_t absapi_progress(const absapi_conn_t *c, const char *item_id, abs_progress_t *out);

// POST /api/session/local-all. `results` gets one entry per session the server
// answered for.
absapi_result_t absapi_post_sessions(const absapi_conn_t *c, const abs_session_t *list, int n, const char *device_id, abs_sync_result_t *results, int *result_count);

// URLs for streaming downloads (http_stream). The file URL needs the
// Authorization header from absapi_auth_header; the cover URL needs none.
void absapi_file_url(const absapi_conn_t *c, const char *item_id, const char *ino, char *out, size_t size);
void absapi_cover_url(const absapi_conn_t *c, const char *item_id, int width, char *out, size_t size);
void absapi_auth_header(const absapi_conn_t *c, char *out, size_t size);

#endif /* ABSAPI_H */
