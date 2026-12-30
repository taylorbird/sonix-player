#include "test.h"

#include "src/system/abs/abssession.h"
#include "src/system/core/json.h"

static void book(abs_book_t *b) {
	memset(b, 0, sizeof(*b));
	snprintf(b->item_id, sizeof(b->item_id), "li_8gch9ve09orgn4fdz8");
	snprintf(b->library_id, sizeof(b->library_id), "lib_c1u6t4p45c35rf0nzd");
	snprintf(b->title, sizeof(b->title), "A \"Quoted\" Title");
	snprintf(b->author, sizeof(b->author), "Ann Author");
	b->duration = 12000.5;
}

static void test_accumulate(void) {
	abs_book_t b;
	book(&b);
	abs_session_t s;
	abssession_begin(&s, &b, 100, 1000000);
	CHECK(strlen(s.id) == 36);
	CHECK(s.id[14] == '4'); // UUID version 4
	CHECK_STR(s.item_id, b.item_id);
	CHECK_NEAR(s.start_time, 100);
	CHECK_NEAR(s.current_time, 100);
	CHECK_NEAR(s.time_listening, 0);
	CHECK(s.started_at_ms == 1000000 && s.updated_at_ms == 1000000);
	abssession_tick(&s, 115, 15, 1015000);
	abssession_tick(&s, 130, 15, 1030000);
	abssession_tick(&s, 140, 7.5, 1037500);
	CHECK_NEAR(s.current_time, 140);
	CHECK_NEAR(s.time_listening, 37.5);
	CHECK(s.updated_at_ms == 1037500);
	CHECK(s.started_at_ms == 1000000);
	abs_session_t other;
	abssession_begin(&other, &b, 0, 0);
	CHECK(strcmp(s.id, other.id) != 0);
}

static void test_json(void) {
	abs_book_t b;
	book(&b);
	abs_session_t s;
	abssession_begin(&s, &b, 100, 1766150000123LL);
	abssession_tick(&s, 160.25, 60, 1766150060123LL);
	char *text = abssession_batch_json(&s, 1, "sonix-r1-abc");
	CHECK(text != NULL);
	json_doc_t doc;
	CHECK(json_parse(text, &doc));
	int root = json_root(&doc);
	char buf[256];
	CHECK(json_obj_str(&doc, json_get(&doc, root, "deviceInfo"), "deviceId", buf, sizeof(buf)));
	CHECK_STR(buf, "sonix-r1-abc");
	CHECK(json_obj_str(&doc, json_get(&doc, root, "deviceInfo"), "clientName", buf, sizeof(buf)));
	CHECK_STR(buf, "Sonix Player");
	int list = json_get(&doc, root, "sessions");
	CHECK(json_len(&doc, list) == 1);
	int o = json_at(&doc, list, 0);
	CHECK(json_obj_str(&doc, o, "id", buf, sizeof(buf)));
	CHECK_STR(buf, s.id);
	CHECK(json_obj_str(&doc, o, "libraryItemId", buf, sizeof(buf)));
	CHECK_STR(buf, "li_8gch9ve09orgn4fdz8");
	CHECK(json_obj_str(&doc, o, "libraryId", buf, sizeof(buf)));
	CHECK_STR(buf, "lib_c1u6t4p45c35rf0nzd");
	CHECK(json_obj_str(&doc, o, "mediaType", buf, sizeof(buf)));
	CHECK_STR(buf, "book");
	CHECK(json_obj_str(&doc, o, "displayTitle", buf, sizeof(buf)));
	CHECK_STR(buf, "A \"Quoted\" Title");
	CHECK(json_obj_str(&doc, o, "displayAuthor", buf, sizeof(buf)));
	CHECK_STR(buf, "Ann Author");
	CHECK(json_obj_long(&doc, o, "playMethod", 0) == 3);
	CHECK_NEAR(json_double(&doc, json_get(&doc, o, "duration"), 0), 12000.5);
	CHECK_NEAR(json_double(&doc, json_get(&doc, o, "startTime"), 0), 100);
	CHECK_NEAR(json_double(&doc, json_get(&doc, o, "currentTime"), 0), 160.25);
	CHECK_NEAR(json_double(&doc, json_get(&doc, o, "timeListening"), 0), 60);
	CHECK(json_obj_llong(&doc, o, "startedAt", 0) == 1766150000123LL);
	CHECK(json_obj_llong(&doc, o, "updatedAt", 0) == 1766150060123LL);
	CHECK(json_get(&doc, o, "failures") < 0); // bookkeeping stays local
	json_free(&doc);
	free(text);
}

static void test_queue(void) {
	const char *dir = test_tmpdir();
	char path[512];
	snprintf(path, sizeof(path), "%s/audiobookshelf.sessions", dir);
	abs_session_t out[8];
	CHECK(abssession_queue_load(path, out, 8) == 0);

	abs_book_t b;
	book(&b);
	abs_session_t a, c, d;
	abssession_begin(&a, &b, 10, 1000);
	abssession_begin(&c, &b, 20, 2000);
	abssession_begin(&d, &b, 30, 3000);
	CHECK(abssession_queue_put(path, &a));
	abssession_tick(&a, 70, 60, 61000);
	a.failures = 2;
	a.retry_after_ms = 99999;
	CHECK(abssession_queue_put(path, &a)); // same id: replaced, not added
	CHECK(abssession_queue_load(path, out, 8) == 1);
	CHECK_STR(out[0].id, a.id);
	CHECK_NEAR(out[0].current_time, 70);
	CHECK_NEAR(out[0].time_listening, 60);
	CHECK(out[0].updated_at_ms == 61000);
	CHECK(out[0].failures == 2 && out[0].retry_after_ms == 99999);
	CHECK_STR(out[0].title, "A \"Quoted\" Title");
	CHECK_STR(out[0].library_id, "lib_c1u6t4p45c35rf0nzd");
	CHECK_NEAR(out[0].duration, 12000.5);

	CHECK(abssession_queue_put(path, &c));
	CHECK(abssession_queue_put(path, &d));
	CHECK(abssession_queue_load(path, out, 8) == 3);
	CHECK(abssession_queue_load(path, out, 2) == 2);
	const char *gone[] = {a.id, d.id};
	CHECK(abssession_queue_remove(path, gone, 2));
	CHECK(abssession_queue_load(path, out, 8) == 1);
	CHECK_STR(out[0].id, c.id);
	CHECK(abssession_queue_remove("/nonexistent-dir-for-test/q", gone, 2));
}

static void test_upload_order(void) {
	abs_book_t b;
	book(&b);
	abs_session_t s[4];
	abssession_begin(&s[0], &b, 0, 2000);
	abssession_begin(&s[1], &b, 0, 9000);
	abssession_begin(&s[2], &b, 0, 1000);
	abssession_begin(&s[3], &b, 0, 5000);
	abssession_sort_for_upload(s, 4);
	CHECK(s[0].updated_at_ms == 9000);
	CHECK(s[1].updated_at_ms == 5000);
	CHECK(s[2].updated_at_ms == 2000);
	CHECK(s[3].updated_at_ms == 1000);
	abssession_sort_for_upload(s, 0); // nothing to do, must not crash
}

// A queue that exists but cannot be read (here: past the size limit) must be
// left alone, never replaced by just the new session.
static void test_unreadable_queue_kept(void) {
	const char *dir = test_tmpdir();
	char path[512];
	snprintf(path, sizeof(path), "%s/audiobookshelf.sessions", dir);
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	static char junk[1024 * 1024];
	memset(junk, 'x', sizeof(junk));
	for (int i = 0; i < 5; i++) {
		fwrite(junk, 1, sizeof(junk), f);
	}
	fclose(f);
	abs_book_t b;
	book(&b);
	abs_session_t s;
	abssession_begin(&s, &b, 0, 1000);
	CHECK(!abssession_queue_put(path, &s));
	const char *ids[] = {s.id};
	CHECK(!abssession_queue_remove(path, ids, 1));
	f = fopen(path, "rb");
	CHECK(f != NULL);
	if (f) {
		fseek(f, 0, SEEK_END);
		CHECK(ftell(f) == 5L * 1024 * 1024); // untouched
		fclose(f);
	}
}

// Plays from 100 s for `secs` seconds in 1 s ticks starting at `t0`.
static abs_track_action_t play(abs_tracker_t *t, const abs_book_t *b, double from, int secs, long long t0, int *saves) {
	abs_track_action_t last = ABS_TRACK_NONE;
	for (int i = 0; i <= secs; i++) {
		last = abstracker_tick(t, b, from + i, true, t0 + i * 1000LL);
		if (last == ABS_TRACK_SAVE && saves) {
			(*saves)++;
		}
	}
	return last;
}

static void test_tracker_gate(void) {
	abs_book_t b;
	book(&b);
	abs_tracker_t t;
	memset(&t, 0, sizeof(t));
	// Opened and paused at once: nothing, ever.
	CHECK(abstracker_tick(&t, &b, 300, false, 1000) == ABS_TRACK_NONE);
	// Four seconds of play: still nothing.
	int saves = 0;
	play(&t, &b, 300, 4, 10000, &saves);
	CHECK(!t.open && saves == 0);
	// Paused before the gate: nothing to close, and the count starts over.
	CHECK(abstracker_tick(&t, &b, 304, false, 15000) == ABS_TRACK_NONE);
	CHECK(t.played_ms == 0);
	// Six seconds: the session opens once five have played, counting them.
	saves = 0;
	play(&t, &b, 304, 6, 20000, &saves);
	CHECK(t.open && saves == 1);
	CHECK_NEAR(t.s.time_listening, 6);
	CHECK_NEAR(t.s.current_time, 310);
	CHECK(t.s.started_at_ms == 20000);
}

static void test_tracker_session(void) {
	abs_book_t b;
	book(&b);
	abs_tracker_t t;
	memset(&t, 0, sizeof(t));
	int saves = 0;
	// 130 s of play: one save at the gate, then one a minute.
	play(&t, &b, 100, 130, 0, &saves);
	CHECK(saves == 3);
	CHECK_NEAR(t.s.time_listening, 130);
	CHECK_NEAR(t.s.current_time, 230);
	// A 40 s jump in the clock (suspended mid-play) adds no listening.
	abstracker_tick(&t, &b, 231, true, 170000);
	CHECK_NEAR(t.s.time_listening, 130);
	// Pause: closed at the paused position.
	CHECK(abstracker_tick(&t, &b, 232, false, 171000) == ABS_TRACK_CLOSE);
	CHECK(!t.open);
	CHECK_NEAR(t.s.current_time, 232);
	CHECK(t.s.updated_at_ms == 171000);
	// Still paused: nothing more.
	CHECK(abstracker_tick(&t, &b, 232, false, 172000) == ABS_TRACK_NONE);
	// Playing again: a new session, with a new id, after the gate.
	char old_id[40];
	snprintf(old_id, sizeof(old_id), "%s", t.s.id);
	play(&t, &b, 232, 6, 200000, NULL);
	CHECK(t.open && strcmp(t.s.id, old_id) != 0);
	CHECK_NEAR(t.s.start_time, 232);
	// Closing from outside (book changed).
	CHECK(abstracker_close(&t, 210000) == ABS_TRACK_CLOSE);
	CHECK(abstracker_close(&t, 211000) == ABS_TRACK_NONE);
}

static void test_offer_jump(void) {
	// Server newer and far enough away: ask.
	CHECK(abs_offer_jump(5000, 1000, false, 900.0, 120.0));
	// Server not newer than the last change here: this player's place stands.
	CHECK(!abs_offer_jump(1000, 1000, false, 900.0, 120.0));
	CHECK(!abs_offer_jump(900, 1000, false, 900.0, 120.0));
	// Newer but within 30 s of where the player is: not worth a question.
	CHECK(!abs_offer_jump(5000, 1000, false, 140.0, 120.0));
	CHECK(abs_offer_jump(5000, 1000, false, 90.0, 120.0)); // behind by 30 s counts
	// Finished elsewhere: no offer in this version.
	CHECK(!abs_offer_jump(5000, 1000, true, 900.0, 120.0));
	// Nothing known here yet (never synced): any newer server place is newer.
	CHECK(abs_offer_jump(5000, 0, false, 900.0, 0.0));
}

int main(void) {
	test_offer_jump();
	test_tracker_gate();
	test_tracker_session();
	test_unreadable_queue_kept();
	test_upload_order();
	test_accumulate();
	test_json();
	test_queue();
	return t_report(__FILE__);
}
