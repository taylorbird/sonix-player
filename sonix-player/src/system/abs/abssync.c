#include "abssync.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/system/abs/abs.h"
#include "src/system/abs/absapi.h"
#include "src/system/abs/absdl.h"
#include "src/system/abs/absjson.h"
#include "src/system/abs/absmap.h"
#include "src/system/abs/abssession.h"
#include "src/system/device/clock.h"
#include "src/system/library/audiobookdb.h"

#define QUEUE_MAX 200
#define BATCH 20
#define RETRY_AFTER_FAILURE_MS (6LL * 3600 * 1000)
#define MAX_FAILURES 5
#define BACKOFF_FIRST_MS 30000
#define BACKOFF_MAX_MS (15 * 60 * 1000)
#define PULL_EVERY_MS (10 * 60 * 1000)
// The last FINISH_MARGIN seconds of the last file count as the end of the
// book, as the player's own finished mark does.
#define FINISH_MARGIN 10.0
#define MAP_MAX 512

// The queue file and the progress map are touched from the GUI thread (new
// sessions) and the worker (uploads, pulls); this keeps them apart.
static pthread_mutex_t files_lock = PTHREAD_MUTEX_INITIALIZER;

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void path_in_config(const char *name, char *out, size_t size) { snprintf(out, size, "%s/%s", abs_config_dir(), name); }

// ---------------------------------------------------------------------------
// The progress map: per book, when its position last changed here (a session
// saved) or was last taken from the server. A server position newer than this
// is one made somewhere else.
// ---------------------------------------------------------------------------

typedef struct {
	char id[ABS_ID_MAX];
	long long ms;
} map_entry_t;

static map_entry_t map[MAP_MAX];
static int map_count;
static bool map_loaded;

static void map_load_locked(void) {
	if (map_loaded) {
		return;
	}
	map_loaded = true;
	char path[512];
	path_in_config("audiobookshelf.progress", path, sizeof(path));
	char *text = abs_read_file(path, 256 * 1024);
	for (char *line = text, *next; line && *line && map_count < MAP_MAX; line = next) {
		next = strchr(line, '\n');
		if (next) {
			*next++ = '\0';
		} else {
			next = line + strlen(line);
		}
		map_entry_t *e = &map[map_count];
		if (sscanf(line, "%63s %lld", e->id, &e->ms) == 2) {
			map_count++;
		}
	}
	free(text);
}

static void map_save_locked(void) {
	absbuf_t o;
	absbuf_init(&o);
	absbuf_printf(&o, "%s", "");
	for (int i = 0; i < map_count; i++) {
		absbuf_printf(&o, "%s %lld\n", map[i].id, map[i].ms);
	}
	char *text = absbuf_take(&o);
	if (text) {
		char path[512];
		path_in_config("audiobookshelf.progress", path, sizeof(path));
		abs_write_file(path, text);
		free(text);
	}
}

static long long map_get_locked(const char *id) {
	map_load_locked();
	for (int i = 0; i < map_count; i++) {
		if (strcmp(map[i].id, id) == 0) {
			return map[i].ms;
		}
	}
	return 0;
}

static void map_set_locked(const char *id, long long ms) {
	map_load_locked();
	for (int i = 0; i < map_count; i++) {
		if (strcmp(map[i].id, id) == 0) {
			if (map[i].ms != ms) {
				map[i].ms = ms;
				map_save_locked();
			}
			return;
		}
	}
	if (map_count < MAP_MAX) {
		snprintf(map[map_count].id, ABS_ID_MAX, "%s", id);
		map[map_count].ms = ms;
		map_count++;
		map_save_locked();
	}
}

// ---------------------------------------------------------------------------
// Up: ticks to sessions (GUI thread)
// ---------------------------------------------------------------------------

static abs_tracker_t tracker;
static abs_book_t current;	   // the sidecar of the book in the tracker
static char seen_dir[1024];	   // the folder of the last tick's file
static bool ours;			   // seen_dir holds a complete Audiobookshelf book
static char playing_dir[1024]; // for the worker: the book loaded in the player

static void queue_session(const abs_session_t *s) {
	char path[512];
	path_in_config("audiobookshelf.sessions", path, sizeof(path));
	pthread_mutex_lock(&files_lock);
	if (!abssession_queue_put(path, s)) {
		fprintf(stderr, "abssync: could not queue a session\n");
	}
	map_set_locked(s->item_id, s->updated_at_ms);
	pthread_mutex_unlock(&files_lock);
}

static void handle(abs_track_action_t a) {
	if (a == ABS_TRACK_NONE) {
		return;
	}
	queue_session(&tracker.s);
	if (a == ABS_TRACK_CLOSE) {
		abs_wake(); // upload now, if online
	}
}

// --- the "server is ahead" check ---

// Asked again when play resumes after a pause this long: the place may have
// moved on another device meanwhile.
#define RECHECK_AFTER_MS 60000
// How long a start waits for the server's answer before going ahead.
#define PEEK_WAIT_MS 10000

typedef enum { PEEK_NONE, PEEK_WAITING, PEEK_DONE } peek_state_t;

// Shared with the worker, under `files_lock`.
static struct {
	peek_state_t state;
	char item_id[ABS_ID_MAX];
	bool ok;
	abs_progress_t p;
} peek;

// GUI thread only.
static long long peek_asked_ms;
static long long last_playing_ms;
static bool holding; // an offer is out: no sessions until it is answered
static abssync_offer_t offer;

bool abssync_offer(abssync_offer_t *out) {
	if (!holding) {
		return false;
	}
	*out = offer;
	return true;
}

void abssync_answer(bool jumped) {
	if (!holding) {
		return;
	}
	holding = false;
	pthread_mutex_lock(&files_lock);
	map_set_locked(offer.item_id, offer.server_ms);
	pthread_mutex_unlock(&files_lock);
	// After a jump the old place is not "listened": the next session starts
	// from where playback now is.
	memset(&tracker, 0, sizeof(tracker));
	last_playing_ms = now_ms();
	printf("abssync: %s: %s\n", offer.title, jumped ? "jumped to the server's place" : "kept the player's place");
}

// Returns true while the start of a session must wait: the server's place is
// being read, or an offer is on screen.
static bool peek_holds(bool playing, double book_seconds) {
	long long now = now_ms();
	bool starting = playing && !tracker.open && (last_playing_ms == 0 || now - last_playing_ms > RECHECK_AFTER_MS);
	if (playing) {
		last_playing_ms = now;
	}
	if (holding) {
		return true;
	}

	pthread_mutex_lock(&files_lock);
	if (starting && peek.state == PEEK_NONE) {
		peek.state = PEEK_WAITING;
		snprintf(peek.item_id, sizeof(peek.item_id), "%s", current.item_id);
		peek_asked_ms = now;
		pthread_mutex_unlock(&files_lock);
		abs_wake();
		return true;
	}
	peek_state_t state = peek.state;
	bool ok = peek.ok;
	abs_progress_t p = peek.p;
	bool same_book = strcmp(peek.item_id, current.item_id) == 0;
	if (state == PEEK_DONE || (state == PEEK_WAITING && now - peek_asked_ms > PEEK_WAIT_MS)) {
		peek.state = PEEK_NONE; // answered, or too slow to wait for
	}
	long long local = map_get_locked(current.item_id);
	pthread_mutex_unlock(&files_lock);

	if (state == PEEK_WAITING) {
		return now - peek_asked_ms <= PEEK_WAIT_MS;
	}
	if (state == PEEK_DONE && ok && same_book && abs_offer_jump(p.last_update_ms, local, p.is_finished, p.current_time, book_seconds)) {
		holding = true;
		offer.serial++;
		snprintf(offer.item_id, sizeof(offer.item_id), "%s", current.item_id);
		snprintf(offer.title, sizeof(offer.title), "%s", current.title);
		snprintf(offer.dir, sizeof(offer.dir), "%s", seen_dir);
		offer.server_pos = p.current_time;
		offer.server_ms = p.last_update_ms;
		printf("abssync: %s: the server is at %.0f s, the player at %.0f s\n", current.title, p.current_time, book_seconds);
		return true;
	}
	return false;
}

// The worker's half: reads the server's place when one is asked for.
static void peek_serve(const absapi_conn_t *c) {
	pthread_mutex_lock(&files_lock);
	bool asked = peek.state == PEEK_WAITING;
	char id[ABS_ID_MAX];
	snprintf(id, sizeof(id), "%s", peek.item_id);
	pthread_mutex_unlock(&files_lock);
	if (!asked) {
		return;
	}
	abs_progress_t p;
	absapi_result_t r = absapi_progress(c, id, &p);
	pthread_mutex_lock(&files_lock);
	if (peek.state == PEEK_WAITING && strcmp(peek.item_id, id) == 0) {
		peek.ok = r == ABSAPI_OK;
		peek.p = p;
		peek.state = PEEK_DONE;
	}
	pthread_mutex_unlock(&files_lock);
}

void abssync_note(const char *file, double seconds, double total, bool playing) {
	if (!file || !file[0]) {
		return;
	}
	char dir[1024];
	const char *slash = strrchr(file, '/');
	if (!slash || (size_t)(slash - file) >= sizeof(dir)) {
		return;
	}
	snprintf(dir, sizeof(dir), "%.*s", (int)(slash - file), file);

	// Another book (or the first tick): close what was open, and read this
	// one's sidecar -- once per book, not once per tick.
	if (strcmp(dir, seen_dir) != 0) {
		if (ours) {
			handle(abstracker_close(&tracker, now_ms()));
		}
		memset(&tracker, 0, sizeof(tracker));
		snprintf(seen_dir, sizeof(seen_dir), "%s", dir);
		ours = absmap_load(dir, &current) && current.complete;
		// A question about the last book no longer applies to this one.
		holding = false;
		last_playing_ms = 0;
		pthread_mutex_lock(&files_lock);
		snprintf(playing_dir, sizeof(playing_dir), "%s", ours ? dir : "");
		peek.state = PEEK_NONE;
		pthread_mutex_unlock(&files_lock);
	}
	if (!ours) {
		return;
	}

	abs_status_t st;
	abs_get_status(&st);
	if (!st.enabled || !clock_is_set()) {
		// Off, or a clock that cannot be trusted: a session stamped with a
		// wrong time would win (or lose) against the other devices wrongly.
		handle(abstracker_close(&tracker, now_ms()));
		return;
	}

	double book_seconds = absmap_to_book(&current, file, seconds);
	if (book_seconds < 0) {
		return;
	}
	const char *name = slash + 1;
	bool last_file = current.track_count > 0 && strcmp(current.tracks[current.track_count - 1].file, name) == 0;
	if (last_file && total > FINISH_MARGIN && seconds >= total - FINISH_MARGIN) {
		book_seconds = current.duration; // the end: the server marks it finished
	}
	if (peek_holds(playing, book_seconds)) {
		return; // nothing recorded until the server's place has been weighed
	}
	handle(abstracker_tick(&tracker, &current, book_seconds, playing, now_ms()));
}

// ---------------------------------------------------------------------------
// The worker: uploads and pulls
// ---------------------------------------------------------------------------

static long long next_upload_ms, backoff_ms;
static long long next_pull_ms;

int abssync_queued(void) {
	static abs_session_t list[QUEUE_MAX];
	char path[512];
	path_in_config("audiobookshelf.sessions", path, sizeof(path));
	pthread_mutex_lock(&files_lock);
	int n = abssession_queue_load(path, list, QUEUE_MAX);
	pthread_mutex_unlock(&files_lock);
	return n;
}

static void upload(const absapi_conn_t *c) {
	static abs_session_t all[QUEUE_MAX], batch[BATCH];
	static abs_sync_result_t results[BATCH];
	long long now = now_ms();
	if (now < next_upload_ms) {
		return;
	}
	char path[512];
	path_in_config("audiobookshelf.sessions", path, sizeof(path));
	pthread_mutex_lock(&files_lock);
	int n = abssession_queue_load(path, all, QUEUE_MAX);
	pthread_mutex_unlock(&files_lock);
	abssession_sort_for_upload(all, n);

	for (int start = 0; start < n;) {
		int count = 0;
		for (; start < n && count < BATCH; start++) {
			if (all[start].retry_after_ms <= now) {
				batch[count++] = all[start];
			}
		}
		if (count == 0) {
			break;
		}
		int got = 0;
		absapi_result_t r = absapi_post_sessions(c, batch, count, abs_device_id(), results, &got);
		if (r != ABSAPI_OK) {
			if (r == ABSAPI_RETRY) {
				backoff_ms = backoff_ms ? backoff_ms * 2 : BACKOFF_FIRST_MS;
				if (backoff_ms > BACKOFF_MAX_MS) {
					backoff_ms = BACKOFF_MAX_MS;
				}
				next_upload_ms = now + backoff_ms;
			}
			fprintf(stderr, "abssync: upload failed: %s\n", absapi_last_error());
			return;
		}
		backoff_ms = 0;

		const char *done[BATCH];
		int ndone = 0;
		pthread_mutex_lock(&files_lock);
		for (int i = 0; i < got; i++) {
			if (results[i].success || results[i].status == 404) {
				done[ndone++] = results[i].id; // taken, or its book is gone
				continue;
			}
			for (int k = 0; k < count; k++) {
				if (strcmp(batch[k].id, results[i].id) == 0) {
					batch[k].failures++;
					batch[k].retry_after_ms = now + RETRY_AFTER_FAILURE_MS;
					if (batch[k].failures >= MAX_FAILURES) {
						done[ndone++] = batch[k].id;
						fprintf(stderr, "abssync: dropping session %s after %d failures\n", batch[k].id, batch[k].failures);
					} else {
						abssession_queue_put(path, &batch[k]);
					}
				}
			}
		}
		abssession_queue_remove(path, done, ndone);
		pthread_mutex_unlock(&files_lock);
		printf("abssync: uploaded %d of %d sessions\n", ndone, count);
	}
}

typedef struct {
	char ids[MAP_MAX][ABS_ID_MAX];
	bool complete[MAP_MAX];
} books_t;

static void pull(const absapi_conn_t *c) {
	static books_t on_card;
	static abs_book_t b;
	long long now = now_ms();
	if (now < next_pull_ms) {
		return;
	}
	next_pull_ms = now + PULL_EVERY_MS;

	int n = absdl_list(on_card.ids, on_card.complete, MAP_MAX);
	for (int i = 0; i < n; i++) {
		if (!on_card.complete[i]) {
			continue;
		}
		char dir[1280];
		if (!absdl_find(on_card.ids[i], dir, sizeof(dir), NULL) || !absmap_load(dir, &b) || b.track_count == 0) {
			continue;
		}
		pthread_mutex_lock(&files_lock);
		bool playing = strcmp(dir, playing_dir) == 0;
		long long local = map_get_locked(b.item_id);
		pthread_mutex_unlock(&files_lock);
		if (playing) {
			continue; // the book in the player is the player's to say
		}

		abs_progress_t p;
		absapi_result_t r = absapi_progress(c, b.item_id, &p);
		if (r == ABSAPI_RETRY) {
			return; // offline again: try at the next pull
		}
		if (r != ABSAPI_OK || !p.found || p.last_update_ms <= local) {
			continue;
		}

		// The book's key in the player's index is found through its first
		// file; a book not indexed yet is left for a later pull.
		char first[1536], key[512];
		snprintf(first, sizeof(first), "%s/%s", dir, b.tracks[0].file);
		if (!audiobookdb_book_for_file(first, key, sizeof(key))) {
			continue;
		}
		if (p.is_finished) {
			audiobookdb_mark_finished(key);
			audiobookdb_save_position(key, first, 0);
		} else {
			int track = 0;
			double secs = 0;
			if (!absmap_from_book(&b, p.current_time, &track, &secs)) {
				continue;
			}
			char file[1536];
			snprintf(file, sizeof(file), "%s/%s", dir, b.tracks[track].file);
			audiobookdb_save_position(key, file, secs);
		}
		pthread_mutex_lock(&files_lock);
		map_set_locked(b.item_id, p.last_update_ms);
		pthread_mutex_unlock(&files_lock);
		printf("abssync: %s: took the server's %s\n", b.title, p.is_finished ? "finished mark" : "position");
	}
}

void abssync_work(void) {
	absapi_conn_t c;
	if (!abs_conn(&c)) {
		return;
	}
	peek_serve(&c); // first: a listener may be waiting on it
	upload(&c);
	pull(&c);
}

#ifdef HOST_BUILD
// Test hook for the simulator run headless, which cannot play a book on its
// own: SONIX_ABS_FAKE_PLAY="<file>|<seconds>" sends a playing tick for
// <file> every second for <seconds>, then a paused one, as the player would.
#include <unistd.h>

static void *fake_play(void *arg) {
	char spec[1100];
	snprintf(spec, sizeof(spec), "%s", (const char *)arg);
	char *bar = strrchr(spec, '|');
	if (!bar) {
		return NULL;
	}
	*bar = '\0';
	int secs = atoi(bar + 1);
	sleep(3); // let the worker's first check finish
	for (int i = 0; i <= secs; i++) {
		abssync_note(spec, 30 + i, 3600, true);
		sleep(1);
	}
	abssync_note(spec, 30 + secs, 3600, false);
	printf("abssync: fake play of %d s done\n", secs);
	return NULL;
}

__attribute__((constructor)) static void fake_play_start(void) {
	const char *spec = getenv("SONIX_ABS_FAKE_PLAY");
	if (spec && spec[0]) {
		pthread_t t;
		if (pthread_create(&t, NULL, fake_play, (void *)spec) == 0) {
			pthread_detach(t);
		}
	}
}
#endif
