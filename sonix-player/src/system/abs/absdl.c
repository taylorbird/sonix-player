#include "absdl.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "src/system/abs/abs.h"
#include "src/system/abs/absapi.h"
#include "src/system/core/lang.h"
#include "src/system/device/system.h"
#include "src/system/library/audiobookdb.h"
#include "src/system/net/http.h"

#define QUEUE_MAX 32
#define CHUNK (64 * 1024)
#define TIMEOUT_SECS 30
// Room kept free on the card beyond the book itself.
#define SPACE_MARGIN (50LL * 1024 * 1024)

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static bool started;

// Under `lock`.
static char queue[QUEUE_MAX][ABS_ID_MAX];
static int queue_len;
static absdl_status_t status;
static bool cancel_asked;
static bool scan_wanted;

static char root[512];

const char *absdl_root(void) {
	const char *sd = storage_sd_root();
	if (!sd || !sd[0]) {
		root[0] = '\0';
	} else {
		snprintf(root, sizeof(root), "%.400s/%s/%s", sd, AUDIOBOOKDB_FOLDER, ABSDL_FOLDER);
	}
	return root;
}

static bool mkdirs(const char *path) {
	char tmp[1024];
	if (snprintf(tmp, sizeof(tmp), "%s", path) >= (int)sizeof(tmp)) {
		return false;
	}
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
				return false;
			}
			*p = '/';
		}
	}
	return mkdir(tmp, 0755) == 0 || errno == EEXIST;
}

static long long file_size(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 ? (long long)st.st_size : -1;
}

// Calls `cb` for every book folder (<root>/<author>/<title>) that has a
// sidecar; stops when it returns false.
typedef bool (*book_cb)(const char *dir, const abs_book_t *b, void *user);

static void for_each_book(book_cb cb, void *user) {
	const char *base = absdl_root();
	if (!base[0]) {
		return;
	}
	DIR *authors = opendir(base);
	if (!authors) {
		return;
	}
	struct dirent *a;
	bool go = true;
	static abs_book_t b; // large; the worker and the UI thread take turns under `scan_lock`
	static pthread_mutex_t scan_lock = PTHREAD_MUTEX_INITIALIZER;
	while (go && (a = readdir(authors))) {
		if (a->d_name[0] == '.') {
			continue;
		}
		char author_dir[1024];
		snprintf(author_dir, sizeof(author_dir), "%s/%s", base, a->d_name);
		DIR *titles = opendir(author_dir);
		if (!titles) {
			continue;
		}
		struct dirent *t;
		while (go && (t = readdir(titles))) {
			if (t->d_name[0] == '.') {
				continue;
			}
			char dir[1280];
			snprintf(dir, sizeof(dir), "%s/%s", author_dir, t->d_name);
			pthread_mutex_lock(&scan_lock);
			if (absmap_load(dir, &b)) {
				go = cb(dir, &b, user);
			}
			pthread_mutex_unlock(&scan_lock);
		}
		closedir(titles);
	}
	closedir(authors);
}

typedef struct {
	const char *item_id;
	char *dir;
	size_t size;
	bool *complete;
	bool found;
} find_t;

static bool find_cb(const char *dir, const abs_book_t *b, void *user) {
	find_t *f = user;
	if (strcmp(b->item_id, f->item_id) != 0) {
		return true;
	}
	snprintf(f->dir, f->size, "%s", dir);
	if (f->complete) {
		*f->complete = b->complete;
	}
	f->found = true;
	return false;
}

bool absdl_find(const char *item_id, char *dir, size_t size, bool *complete) {
	find_t f = {item_id, dir, size, complete, false};
	for_each_book(find_cb, &f);
	return f.found;
}

typedef struct {
	char (*ids)[ABS_ID_MAX];
	bool *complete;
	int max, n;
} list_t;

static bool list_cb(const char *dir, const abs_book_t *b, void *user) {
	(void)dir;
	list_t *l = user;
	snprintf(l->ids[l->n], ABS_ID_MAX, "%s", b->item_id);
	l->complete[l->n] = b->complete;
	return ++l->n < l->max;
}

int absdl_list(char (*ids)[ABS_ID_MAX], bool *complete, int max) {
	list_t l = {ids, complete, max, 0};
	if (max > 0) {
		for_each_book(list_cb, &l);
	}
	return l.n;
}

static int queue_index_locked(const char *item_id) {
	for (int i = 0; i < queue_len; i++) {
		if (strcmp(queue[i], item_id) == 0) {
			return i;
		}
	}
	return -1;
}

bool absdl_pending(const char *item_id) {
	pthread_mutex_lock(&lock);
	bool pending = queue_index_locked(item_id) >= 0 || (status.state == ABSDL_RUNNING && strcmp(status.item_id, item_id) == 0);
	pthread_mutex_unlock(&lock);
	return pending;
}

bool absdl_start(const char *item_id) {
	if (!started || !item_id || !item_id[0] || strlen(item_id) >= ABS_ID_MAX) {
		return false;
	}
	pthread_mutex_lock(&lock);
	bool ok = queue_len < QUEUE_MAX && queue_index_locked(item_id) < 0 && !(status.state == ABSDL_RUNNING && strcmp(status.item_id, item_id) == 0);
	if (ok) {
		snprintf(queue[queue_len++], ABS_ID_MAX, "%s", item_id);
		status.queued = queue_len;
		pthread_cond_signal(&wake);
	}
	pthread_mutex_unlock(&lock);
	return ok;
}

void absdl_cancel(const char *item_id) {
	pthread_mutex_lock(&lock);
	int i = queue_index_locked(item_id);
	if (i >= 0) {
		memmove(&queue[i], &queue[i + 1], (size_t)(queue_len - i - 1) * sizeof(queue[0]));
		queue_len--;
		status.queued = queue_len;
	}
	if (status.state == ABSDL_RUNNING && strcmp(status.item_id, item_id) == 0) {
		cancel_asked = true;
	}
	pthread_mutex_unlock(&lock);
}

void absdl_get_status(absdl_status_t *out) {
	pthread_mutex_lock(&lock);
	*out = status;
	pthread_mutex_unlock(&lock);
}

bool absdl_busy(void) {
	pthread_mutex_lock(&lock);
	bool busy = status.state == ABSDL_RUNNING || queue_len > 0;
	pthread_mutex_unlock(&lock);
	return busy;
}

static void set_progress(long long done) {
	pthread_mutex_lock(&lock);
	status.done = done;
	pthread_mutex_unlock(&lock);
}

static bool cancelled(void) {
	pthread_mutex_lock(&lock);
	bool c = cancel_asked;
	pthread_mutex_unlock(&lock);
	return c;
}

static void fail(const char *why) {
	pthread_mutex_lock(&lock);
	snprintf(status.error, sizeof(status.error), "%s", why);
	fprintf(stderr, "absdl: %s: %s\n", status.item_id, why);
	pthread_mutex_unlock(&lock);
}

typedef enum { FETCH_OK, FETCH_FAILED, FETCH_CANCELLED } fetch_t;

// Fetches one track into `dir`, resuming a .part file. `before` is the bytes
// of the book already on the card, for the progress figure.
static fetch_t fetch_track(const absapi_conn_t *c, const abs_book_t *b, const abs_track_t *t, const char *dir, long long before, long long *got_out) {
	char final[1536], part[1536];
	snprintf(final, sizeof(final), "%s/%s", dir, t->file);
	snprintf(part, sizeof(part), "%s/.%s.part", dir, t->file);
	*got_out = 0;
	long long have = file_size(final);
	if (have >= 0) {
		*got_out = have;
		return FETCH_OK; // finished in an earlier run: only whole files are renamed
	}

	long long offset = file_size(part);
	if (offset < 0) {
		offset = 0;
	}
	char url[1024], headers[1300];
	absapi_file_url(c, b->item_id, t->ino, url, sizeof(url));
	absapi_auth_header(c, headers, sizeof(headers));
	if (offset > 0) {
		size_t used = strlen(headers);
		snprintf(headers + used, sizeof(headers) - used, "Range: bytes=%lld-\r\n", offset);
	}

	http_stream_t st;
	int code = 0;
	if (!http_stream_open_ex(&st, url, headers, TIMEOUT_SECS, &code)) {
		char why[160];
		const char *e = http_last_error();
		if (code == 401 || code == 403) {
			snprintf(why, sizeof(why), "%s", tr("abs_key_rejected"));
		} else if (code == 416) {
			// The .part is as long as the file or longer: start it again.
			unlink(part);
			snprintf(why, sizeof(why), "%s", tr("abs_download_failed"));
		} else if (code) {
			snprintf(why, sizeof(why), "%s (%d)", tr("abs_download_failed"), code);
		} else {
			snprintf(why, sizeof(why), "%s", e && e[0] ? e : tr("abs_unreachable"));
		}
		fail(why);
		return FETCH_FAILED;
	}
	if (code == 200 && offset > 0) {
		offset = 0; // the server sent the whole file: start the .part over
	}
	FILE *f = fopen(part, offset > 0 ? "ab" : "wb");
	if (!f) {
		http_stream_close(&st);
		fail(tr("abs_cannot_write"));
		return FETCH_FAILED;
	}

	char *buf = malloc(CHUNK);
	long long got = offset;
	long long expected = st.content_length > 0 ? offset + st.content_length : 0;
	fetch_t result = FETCH_OK;
	if (!buf) {
		result = FETCH_FAILED;
		fail("out of memory");
	}
	while (result == FETCH_OK) {
		if (cancelled()) {
			result = FETCH_CANCELLED;
			break;
		}
		int n = http_stream_read(&st, buf, CHUNK);
		if (n == 0) {
			break;
		}
		if (n < 0) {
			result = FETCH_FAILED;
			fail(tr("abs_connection_lost"));
			break;
		}
		if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
			result = FETCH_FAILED;
			fail(tr("abs_cannot_write"));
			break;
		}
		got += n;
		set_progress(before + got);
	}
	free(buf);
	http_stream_close(&st);
	bool closed = fclose(f) == 0;
	if (result != FETCH_OK) {
		return result;
	}
	if (!closed || (expected && got != expected)) {
		fail(tr("abs_connection_lost"));
		return FETCH_FAILED;
	}
	if (rename(part, final) != 0) {
		fail(tr("abs_cannot_write"));
		return FETCH_FAILED;
	}
	*got_out = got;
	return FETCH_OK;
}

// The cover, best effort: a book without one still plays.
static void fetch_cover(const absapi_conn_t *c, const char *item_id, const char *dir) {
	char path[1536], tmp[1600], url[1024];
	snprintf(path, sizeof(path), "%s/cover.jpg", dir);
	if (file_size(path) > 0) {
		return;
	}
	snprintf(tmp, sizeof(tmp), "%s/.cover.jpg.part", dir);
	absapi_cover_url(c, item_id, 600, url, sizeof(url));
	http_stream_t st;
	if (!http_stream_open(&st, url, TIMEOUT_SECS)) {
		return;
	}
	FILE *f = fopen(tmp, "wb");
	bool ok = f != NULL;
	char buf[8192];
	int n;
	while (ok && (n = http_stream_read(&st, buf, sizeof(buf))) > 0) {
		ok = fwrite(buf, 1, (size_t)n, f) == (size_t)n;
	}
	http_stream_close(&st);
	if (f) {
		ok = fclose(f) == 0 && ok;
	}
	if (!ok || rename(tmp, path) != 0) {
		unlink(tmp);
	}
}

static void run_job(const char *item_id) {
	static abs_book_t b, old; // large: kept off the worker's stack
	absapi_conn_t c;
	if (!abs_conn(&c)) {
		fail(tr("abs_not_set_up"));
		return;
	}
	if (!abs_online()) {
		fail(tr("enable_wi_fi_first"));
		return;
	}
	if (!absdl_root()[0]) {
		fail(tr("abs_no_card"));
		return;
	}
	absapi_result_t r = absapi_item(&c, item_id, &b);
	if (r != ABSAPI_OK) {
		fail(r == ABSAPI_AUTH ? tr("abs_key_rejected") : absapi_last_error());
		return;
	}
	pthread_mutex_lock(&lock);
	snprintf(status.title, sizeof(status.title), "%s", b.title);
	status.total = b.size;
	pthread_mutex_unlock(&lock);

	// A book started before keeps its folder, even if its title has changed.
	char dir[1280];
	bool done_before = false;
	if (!absdl_find(item_id, dir, sizeof(dir), &done_before) && !absmap_book_dir(absdl_root(), &b, dir, sizeof(dir))) {
		fail(tr("abs_cannot_write"));
		return;
	}
	if (!mkdirs(dir)) {
		fail(tr("abs_cannot_write"));
		return;
	}

	// Room on the card for what is still to come.
	long long on_card = 0;
	for (int i = 0; i < b.track_count; i++) {
		char p[1536];
		snprintf(p, sizeof(p), "%s/%s", dir, b.tracks[i].file);
		long long s = file_size(p);
		if (s < 0) {
			snprintf(p, sizeof(p), "%s/.%s.part", dir, b.tracks[i].file);
			s = file_size(p);
		}
		on_card += s > 0 ? s : 0;
	}
	struct statvfs vfs;
	if (statvfs(dir, &vfs) == 0) {
		long long free_bytes = (long long)vfs.f_bavail * (long long)vfs.f_frsize;
		if (b.size - on_card + SPACE_MARGIN > free_bytes) {
			fail(tr("abs_no_space"));
			return;
		}
	}

	// The sidecar goes first, marked incomplete: that is what lets the next
	// start find and resume this book.
	if (!absmap_load(dir, &old) || !old.complete) {
		b.complete = false;
		if (!absmap_save(dir, &b)) {
			fail(tr("abs_cannot_write"));
			return;
		}
	}

	long long before = 0;
	for (int i = 0; i < b.track_count; i++) {
		long long got = 0;
		fetch_t f = fetch_track(&c, &b, &b.tracks[i], dir, before, &got);
		if (f != FETCH_OK) {
			if (f == FETCH_CANCELLED) {
				fail(tr("abs_download_cancelled"));
			}
			return;
		}
		before += got;
		set_progress(before);
	}
	fetch_cover(&c, item_id, dir);

	b.complete = true;
	if (!absmap_save(dir, &b)) {
		fail(tr("abs_cannot_write"));
		return;
	}
	pthread_mutex_lock(&lock);
	status.error[0] = '\0';
	scan_wanted = true;
	pthread_mutex_unlock(&lock);
	printf("absdl: %s downloaded to %s\n", b.title, dir);
}

// Starts the audiobook scan so a finished book shows up. A scan already
// running may have passed its folder, so this waits for it and starts another.
static void scan_if_wanted(void) {
	pthread_mutex_lock(&lock);
	bool want = scan_wanted;
	pthread_mutex_unlock(&lock);
	if (!want) {
		return;
	}
	const char *sd = storage_sd_root();
	if (!sd || !sd[0]) {
		// No card, nothing to scan: the scan at the next card insert covers it.
		pthread_mutex_lock(&lock);
		scan_wanted = false;
		pthread_mutex_unlock(&lock);
		return;
	}
	char scan_root[512];
	snprintf(scan_root, sizeof(scan_root), "%.400s/%s", sd, AUDIOBOOKDB_FOLDER);
	// Tried every 5 s while a scan is running. Give up after five minutes: a
	// scan that cannot start at all (no index open) would otherwise keep this
	// thread waking forever. The next manual rescan picks the book up.
	static int attempts;
	bool started_scan = !audiobookdb_scan_running() && audiobookdb_scan_start(scan_root);
	if (started_scan || ++attempts >= 60) {
		if (!started_scan) {
			fprintf(stderr, "absdl: could not start the audiobook scan\n");
		}
		attempts = 0;
		pthread_mutex_lock(&lock);
		scan_wanted = false;
		pthread_mutex_unlock(&lock);
	}
}

static void *worker_main(void *arg) {
	(void)arg;
	for (;;) {
		pthread_mutex_lock(&lock);
		while (queue_len == 0) {
			if (scan_wanted) {
				// Look again in a few seconds for a scan to start.
				pthread_mutex_unlock(&lock);
				scan_if_wanted();
				sleep(5);
				pthread_mutex_lock(&lock);
				continue;
			}
			pthread_cond_wait(&wake, &lock);
		}
		char item_id[ABS_ID_MAX];
		snprintf(item_id, sizeof(item_id), "%s", queue[0]);
		memmove(&queue[0], &queue[1], (size_t)(queue_len - 1) * sizeof(queue[0]));
		queue_len--;
		memset(&status, 0, sizeof(status));
		status.state = ABSDL_RUNNING;
		status.queued = queue_len;
		snprintf(status.item_id, sizeof(status.item_id), "%s", item_id);
		cancel_asked = false;
		pthread_mutex_unlock(&lock);

		run_job(item_id);

		pthread_mutex_lock(&lock);
		status.state = status.error[0] ? ABSDL_FAILED : ABSDL_DONE;
		cancel_asked = false;
		pthread_mutex_unlock(&lock);
		scan_if_wanted();
	}
	return NULL;
}

static bool resume_cb(const char *dir, const abs_book_t *b, void *user) {
	(void)dir;
	(void)user;
	if (!b->complete) {
		absdl_start(b->item_id);
	}
	return true;
}

void absdl_init(void) {
	if (started) {
		return;
	}
	pthread_t thread;
	if (pthread_create(&thread, NULL, worker_main, NULL) != 0) {
		fprintf(stderr, "absdl: cannot start the worker\n");
		return;
	}
	pthread_detach(thread);
	started = true;
	for_each_book(resume_cb, NULL);
#ifdef HOST_BUILD
	// Test hook for the simulator, which has no way to tap a Download button
	// when run headless.
	const char *item = getenv("SONIX_ABS_DOWNLOAD");
	if (item && item[0]) {
		absdl_start(item);
	}
#endif
}

typedef struct {
	const char *item_id;
	bool deleted;
} delete_t;

static bool remove_tree(const char *path) {
	DIR *d = opendir(path);
	if (!d) {
		return false;
	}
	struct dirent *e;
	bool ok = true;
	while ((e = readdir(d))) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
			continue;
		}
		char p[1536];
		snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
		struct stat st;
		if (lstat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
			ok = remove_tree(p) && ok;
		} else {
			ok = unlink(p) == 0 && ok;
		}
	}
	closedir(d);
	return rmdir(path) == 0 && ok;
}

bool absdl_delete(const char *item_id) {
	if (absdl_pending(item_id)) {
		return false;
	}
	char dir[1280];
	if (!absdl_find(item_id, dir, sizeof(dir), NULL)) {
		return false;
	}
	bool ok = remove_tree(dir);
	// An author folder left empty goes too.
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = '\0';
		rmdir(dir); // fails, harmlessly, when other books remain
	}
	pthread_mutex_lock(&lock);
	scan_wanted = true;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
	return ok;
}
