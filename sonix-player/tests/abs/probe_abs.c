// Read-only check of absapi against a real Audiobookshelf server.
//
//   ABS_SERVER=https://... ABS_KEY=... ./probe_abs
//
// Lists libraries, the first page of the first book library, and the details
// and progress of the first book. Changes nothing on the server. Built by
// `make abs-probe` in the dev container (it links http.c and OpenSSL).
#include <stdio.h>
#include <stdlib.h>

#include "src/system/abs/absapi.h"

// http.c and tls.c reach into lang.c (which pulls in LVGL) and config.c only
// for these two; the probe needs neither.
const char *tr(const char *text) { return text; }
const char *config_get(const char *section, const char *key, const char *fallback) {
	(void)section;
	(void)key;
	return fallback;
}

static const char *name(absapi_result_t r) {
	static const char *n[] = {"OK", "NOT_FOUND", "AUTH", "REFUSED", "RETRY"};
	return n[r];
}

int main(void) {
	absapi_conn_t c;
	if (!absapi_conn_init(&c, getenv("ABS_SERVER"), getenv("ABS_KEY"))) {
		fprintf(stderr, "set ABS_SERVER and ABS_KEY\n");
		return 2;
	}
	char user[128];
	absapi_result_t r = absapi_me(&c, user, sizeof(user));
	printf("me: %s user=%s %s\n", name(r), r == ABSAPI_OK ? user : "", absapi_last_error());
	if (r != ABSAPI_OK) {
		return 1;
	}

	abs_library_t libs[16];
	int nlib = 0;
	r = absapi_libraries(&c, libs, 16, &nlib);
	printf("libraries: %s, %d book libraries\n", name(r), nlib);
	for (int i = 0; i < nlib; i++) {
		printf("  %s  %s\n", libs[i].id, libs[i].name);
	}
	if (nlib == 0) {
		return 1;
	}

	abs_item_summary_t items[5];
	int n = 0, total = 0;
	r = absapi_items_page(&c, libs[0].id, 0, 5, items, &n, &total);
	printf("items page 0: %s, %d of %d\n", name(r), n, total);
	for (int i = 0; i < n; i++) {
		printf("  %s  %.0fs  %lld bytes  %s / %s\n", items[i].id, items[i].duration, items[i].size, items[i].author, items[i].title);
	}
	if (n == 0) {
		return 1;
	}

	static abs_book_t b;
	r = absapi_item(&c, items[0].id, &b);
	printf("item: %s, %d tracks, %.1fs, lib=%s\n", name(r), b.track_count, b.duration, b.library_id);
	for (int i = 0; i < b.track_count && i < 5; i++) {
		printf("  #%d ino=%s off=%.3f dur=%.3f %s\n", b.tracks[i].index, b.tracks[i].ino, b.tracks[i].start_offset, b.tracks[i].duration, b.tracks[i].file);
	}

	abs_progress_t p;
	r = absapi_progress(&c, items[0].id, &p);
	printf("progress: %s found=%d t=%.1f finished=%d lastUpdate=%lld\n", name(r), p.found, p.current_time, p.is_finished, p.last_update_ms);

	if (b.track_count > 0) {
		char url[1024];
		absapi_file_url(&c, b.item_id, b.tracks[0].ino, url, sizeof(url));
		printf("file url: %s\n", url);
	}
	return 0;
}
