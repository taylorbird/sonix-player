#include "abssession.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "src/system/abs/absjson.h"
#include "src/system/core/json.h"

// A queue line is well under 2 KB; a thousand sessions is weeks offline.
#define QUEUE_LIMIT (4 * 1024 * 1024)

static void make_uuid(char out[40]) {
	unsigned char r[16];
	FILE *f = fopen("/dev/urandom", "rb");
	bool got = f && fread(r, 1, sizeof(r), f) == sizeof(r);
	if (f) {
		fclose(f);
	}
	if (!got) {
		static unsigned seed;
		if (!seed) {
			seed = (unsigned)time(NULL) ^ (unsigned)clock();
		}
		for (int i = 0; i < 16; i++) {
			r[i] = (unsigned char)(rand_r(&seed) >> 7);
		}
	}
	r[6] = (unsigned char)((r[6] & 0x0f) | 0x40); // version 4
	r[8] = (unsigned char)((r[8] & 0x3f) | 0x80); // RFC 4122 variant
	snprintf(out, 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
}

void abssession_begin(abs_session_t *s, const abs_book_t *b, double book_seconds, long long now_ms) {
	memset(s, 0, sizeof(*s));
	make_uuid(s->id);
	snprintf(s->item_id, sizeof(s->item_id), "%s", b->item_id);
	snprintf(s->library_id, sizeof(s->library_id), "%s", b->library_id);
	snprintf(s->title, sizeof(s->title), "%s", b->title);
	snprintf(s->author, sizeof(s->author), "%s", b->author);
	s->duration = b->duration;
	s->start_time = book_seconds;
	s->current_time = book_seconds;
	s->started_at_ms = now_ms;
	s->updated_at_ms = now_ms;
}

void abssession_tick(abs_session_t *s, double book_seconds, double listened, long long now_ms) {
	s->current_time = book_seconds;
	if (listened > 0) {
		s->time_listening += listened;
	}
	s->updated_at_ms = now_ms;
}

abs_track_action_t abstracker_close(abs_tracker_t *t, long long now_ms) {
	t->playing = false;
	t->played_ms = 0;
	if (!t->open) {
		return ABS_TRACK_NONE;
	}
	t->open = false;
	abssession_tick(&t->s, t->s.current_time, 0, now_ms);
	return ABS_TRACK_CLOSE;
}

abs_track_action_t abstracker_tick(abs_tracker_t *t, const abs_book_t *b, double book_seconds, bool playing, long long now_ms) {
	if (!playing) {
		if (t->open) {
			t->s.current_time = book_seconds;
		}
		return abstracker_close(t, now_ms);
	}

	long long delta = t->playing ? now_ms - t->last_ms : 0;
	if (delta < 0 || delta > ABS_TICK_GAP_MS) {
		delta = 0; // a suspend, or the clock was set: not listening
	}
	t->playing = true;
	t->last_ms = now_ms;

	if (!t->open) {
		t->played_ms += delta;
		if (t->played_ms < ABS_ENGAGE_MS) {
			return ABS_TRACK_NONE;
		}
		// Engaged: the session starts where the listening did.
		double played = (double)t->played_ms / 1000.0;
		double start = book_seconds - played > 0 ? book_seconds - played : 0;
		abssession_begin(&t->s, b, start, now_ms - t->played_ms);
		abssession_tick(&t->s, book_seconds, played, now_ms);
		t->open = true;
		t->played_ms = 0;
		t->last_save_ms = now_ms;
		return ABS_TRACK_SAVE;
	}

	abssession_tick(&t->s, book_seconds, (double)delta / 1000.0, now_ms);
	if (now_ms - t->last_save_ms >= ABS_SAVE_EVERY_MS) {
		t->last_save_ms = now_ms;
		return ABS_TRACK_SAVE;
	}
	return ABS_TRACK_NONE;
}

bool abs_offer_jump(long long server_ms, long long local_ms, bool server_finished, double server_pos, double local_pos) {
	if (server_finished || server_ms <= local_ms) {
		return false;
	}
	double gap = server_pos - local_pos;
	return gap >= ABS_OFFER_MIN_GAP || gap <= -ABS_OFFER_MIN_GAP;
}

static int newest_first(const void *a, const void *b) {
	long long x = ((const abs_session_t *)a)->updated_at_ms, y = ((const abs_session_t *)b)->updated_at_ms;
	return x < y ? 1 : x > y ? -1 : 0;
}

void abssession_sort_for_upload(abs_session_t *list, int n) {
	if (n > 1) {
		qsort(list, (size_t)n, sizeof(*list), newest_first);
	}
}

// The fields the server reads. `local` adds the upload bookkeeping, for the
// queue file only.
static void write_session(absbuf_t *o, const abs_session_t *s, bool local) {
	absbuf_printf(o, "{\"id\":");
	absbuf_json_str(o, s->id);
	absbuf_printf(o, ",\"libraryItemId\":");
	absbuf_json_str(o, s->item_id);
	absbuf_printf(o, ",\"libraryId\":");
	absbuf_json_str(o, s->library_id);
	absbuf_printf(o, ",\"mediaType\":\"book\",\"playMethod\":3,\"mediaPlayer\":\"sonix\",\"displayTitle\":");
	absbuf_json_str(o, s->title);
	absbuf_printf(o, ",\"displayAuthor\":");
	absbuf_json_str(o, s->author);
	absbuf_printf(o, ",\"duration\":");
	absbuf_json_num(o, s->duration);
	absbuf_printf(o, ",\"startTime\":");
	absbuf_json_num(o, s->start_time);
	absbuf_printf(o, ",\"currentTime\":");
	absbuf_json_num(o, s->current_time);
	absbuf_printf(o, ",\"timeListening\":");
	absbuf_json_num(o, s->time_listening);
	absbuf_printf(o, ",\"startedAt\":%lld,\"updatedAt\":%lld", s->started_at_ms, s->updated_at_ms);
	if (local) {
		absbuf_printf(o, ",\"failures\":%d,\"retryAfter\":%lld", s->failures, s->retry_after_ms);
	}
	absbuf_printf(o, "}");
}

char *abssession_to_json(const abs_session_t *s) {
	absbuf_t o;
	absbuf_init(&o);
	write_session(&o, s, false);
	return absbuf_take(&o);
}

char *abssession_batch_json(const abs_session_t *list, int n, const char *device_id) {
	absbuf_t o;
	absbuf_init(&o);
	absbuf_printf(&o, "{\"sessions\":[");
	for (int i = 0; i < n; i++) {
		if (i) {
			absbuf_printf(&o, ",");
		}
		write_session(&o, &list[i], false);
	}
	absbuf_printf(&o, "],\"deviceInfo\":{\"clientName\":\"Sonix Player\",\"deviceId\":");
	absbuf_json_str(&o, device_id);
	absbuf_printf(&o, "}}");
	return absbuf_take(&o);
}

static bool parse_line(const char *line, abs_session_t *s) {
	memset(s, 0, sizeof(*s));
	json_doc_t doc;
	if (!json_parse(line, &doc)) {
		return false;
	}
	int o = json_root(&doc);
	json_obj_str(&doc, o, "id", s->id, sizeof(s->id));
	json_obj_str(&doc, o, "libraryItemId", s->item_id, sizeof(s->item_id));
	json_obj_str(&doc, o, "libraryId", s->library_id, sizeof(s->library_id));
	json_obj_str(&doc, o, "displayTitle", s->title, sizeof(s->title));
	json_obj_str(&doc, o, "displayAuthor", s->author, sizeof(s->author));
	s->duration = json_double(&doc, json_get(&doc, o, "duration"), 0);
	s->start_time = json_double(&doc, json_get(&doc, o, "startTime"), 0);
	s->current_time = json_double(&doc, json_get(&doc, o, "currentTime"), 0);
	s->time_listening = json_double(&doc, json_get(&doc, o, "timeListening"), 0);
	s->started_at_ms = json_obj_llong(&doc, o, "startedAt", 0);
	s->updated_at_ms = json_obj_llong(&doc, o, "updatedAt", 0);
	s->failures = (int)json_obj_long(&doc, o, "failures", 0);
	s->retry_after_ms = json_obj_llong(&doc, o, "retryAfter", 0);
	json_free(&doc);
	return s->id[0] && s->item_id[0];
}

// Calls `keep` for every line of the queue; a line it returns false for is
// dropped. Lines that do not parse are dropped as well. `extra`, when given, is
// appended at the end. The file is rewritten through a rename.
typedef bool (*line_cb)(const abs_session_t *s, void *user);

// True when the queue file is there, whether or not it can be read.
static bool queue_exists(const char *path) {
	struct stat st;
	return stat(path, &st) == 0;
}

static bool rewrite(const char *path, line_cb keep, void *user, const abs_session_t *extra) {
	char *text = abs_read_file(path, QUEUE_LIMIT);
	if (!text && queue_exists(path)) {
		// Unreadable or oversized: rewriting it from nothing would throw away
		// every session waiting in it.
		fprintf(stderr, "abssession: cannot read %s; leaving it as it is\n", path);
		return false;
	}
	absbuf_t o;
	absbuf_init(&o);
	absbuf_printf(&o, "%s", "");
	for (char *line = text, *next; line && *line; line = next) {
		next = strchr(line, '\n');
		if (next) {
			*next++ = '\0';
		} else {
			next = line + strlen(line);
		}
		abs_session_t s;
		if (parse_line(line, &s) && keep(&s, user)) {
			write_session(&o, &s, true);
			absbuf_printf(&o, "\n");
		}
	}
	free(text);
	if (extra) {
		write_session(&o, extra, true);
		absbuf_printf(&o, "\n");
	}
	char *out = absbuf_take(&o);
	if (!out) {
		return false;
	}
	bool ok;
	if (!out[0]) {
		ok = remove(path) == 0 || errno == ENOENT;
	} else {
		ok = abs_write_file(path, out);
	}
	free(out);
	return ok;
}

static bool keep_other_ids(const abs_session_t *s, void *user) { return strcmp(s->id, (const char *)user) != 0; }

bool abssession_queue_put(const char *path, const abs_session_t *s) { return rewrite(path, keep_other_ids, (void *)s->id, s); }

typedef struct {
	const char *const *ids;
	int n;
} id_set_t;

static bool keep_unlisted(const abs_session_t *s, void *user) {
	const id_set_t *set = user;
	for (int i = 0; i < set->n; i++) {
		if (strcmp(s->id, set->ids[i]) == 0) {
			return false;
		}
	}
	return true;
}

bool abssession_queue_remove(const char *path, const char *const *ids, int n) {
	if (!queue_exists(path)) {
		return true;
	}
	id_set_t set = {ids, n};
	return rewrite(path, keep_unlisted, &set, NULL);
}

int abssession_queue_load(const char *path, abs_session_t *out, int max) {
	char *text = abs_read_file(path, QUEUE_LIMIT);
	int n = 0;
	for (char *line = text, *next; line && *line && n < max; line = next) {
		next = strchr(line, '\n');
		if (next) {
			*next++ = '\0';
		} else {
			next = line + strlen(line);
		}
		if (parse_line(line, &out[n])) {
			n++;
		}
	}
	free(text);
	return n;
}
