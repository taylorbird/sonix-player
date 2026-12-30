// Audiobookshelf API responses, read into plain structs. No I/O here: the
// functions take the response text, so they can be tested against saved
// responses.
#ifndef ABSPARSE_H
#define ABSPARSE_H

#include <stdbool.h>

#include "src/system/abs/absmap.h"

typedef struct {
	char id[ABS_ID_MAX];
	char name[128];
} abs_library_t;

typedef struct {
	char id[ABS_ID_MAX];
	char title[256];
	char author[256];
	double duration;
	long long size;
} abs_item_summary_t;

typedef struct {
	bool found;
	double current_time;
	double duration;
	bool is_finished;
	long long last_update_ms;
} abs_progress_t;

typedef struct {
	char id[64];
	bool success;
	bool progress_synced;
	int status; // the server's statusCode for a failure, 0 when it sent none
} abs_sync_result_t;

// GET /api/libraries. Only libraries of books; podcast libraries are skipped.
// Returns how many were written, or -1 when the text is not a library list.
int absparse_libraries(const char *json, abs_library_t *out, int max);

// GET /api/libraries/:id/items. Returns how many were written, -1 on bad text.
// *total_out gets the library's total item count.
int absparse_items_page(const char *json, abs_item_summary_t *out, int max, int *total_out);

// GET /api/items/:id?expanded=1. Fills the book with its track table: each
// media.tracks entry matched by index to its media.audioFiles entry for the
// inode and file name. Files the server excludes (index -1) are left out. The
// local file name is "<NN> - <server file name>", the number padded to the
// width of the largest index so names sort in playing order. `server` is
// stored as given.
// `complete` is left false.
bool absparse_item(const char *json, const char *server, abs_book_t *out);

// GET /api/me/progress/:id. False on bad text. A 404 never reaches here: the
// caller sets found = false itself.
bool absparse_progress(const char *json, abs_progress_t *out);

// POST /api/session/local-all reply. Returns how many results were written,
// -1 on bad text.
int absparse_local_all_reply(const char *json, abs_sync_result_t *out, int max);

#endif /* ABSPARSE_H */
