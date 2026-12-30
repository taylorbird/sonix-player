#include "abspage.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/library/audiobooks.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/settings/abssettings.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/abs/abs.h"
#include "src/system/abs/absdl.h"
#include "src/system/abs/abssync.h"
#include "src/system/core/lang.h"
#include "src/system/library/audiobookdb.h"
#include "src/system/playback/audiobook.h"

#define TICK_MS 400
#define PER_PAGE 50
#define MAX_BOOKS 400
#define MAX_LIBS 16

// ---------------------------------------------------------------------------
// The worker: one request at a time, off the LVGL thread. The timer below
// sees a finished request by its serial going up.
// ---------------------------------------------------------------------------

typedef enum { REQ_NONE, REQ_LIBRARIES, REQ_BOOKS, REQ_BOOK } req_t;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static bool worker_started;

// Under `lock`.
static req_t pending;
static char pending_id[ABS_ID_MAX];
static unsigned serial; // goes up when a request finishes
static req_t done_kind; // what finished
static bool done_ok;
static char done_error[200];

// Results, written by the worker before `serial` goes up and read by the UI
// thread after it sees it. Only one request is ever in flight.
static abs_library_t libs[MAX_LIBS];
static int lib_count;
static abs_item_summary_t books[MAX_BOOKS];
static int book_count, book_total;
static abs_book_t book;
static abs_progress_t book_progress;

static void finish(req_t kind, bool ok, const char *why) {
	pthread_mutex_lock(&lock);
	done_kind = kind;
	done_ok = ok;
	snprintf(done_error, sizeof(done_error), "%s", ok ? "" : why);
	serial++;
	pthread_mutex_unlock(&lock);
}

static const char *why(absapi_result_t r) {
	if (r == ABSAPI_AUTH) {
		return tr("abs_key_rejected");
	}
	const char *e = absapi_last_error();
	return e && e[0] ? e : tr("abs_unreachable");
}

static void do_request(req_t kind, const char *id) {
	absapi_conn_t c;
	if (!abs_conn(&c)) {
		finish(kind, false, tr("abs_not_set_up"));
		return;
	}
	if (!abs_online()) {
		finish(kind, false, tr("enable_wi_fi_first"));
		return;
	}
	absapi_result_t r = ABSAPI_OK;
	if (kind == REQ_LIBRARIES) {
		r = absapi_libraries(&c, libs, MAX_LIBS, &lib_count);
	} else if (kind == REQ_BOOKS) {
		book_count = 0;
		book_total = 0;
		for (int page = 0; r == ABSAPI_OK && book_count < MAX_BOOKS; page++) {
			int n = 0, total = 0;
			int room = MAX_BOOKS - book_count < PER_PAGE ? MAX_BOOKS - book_count : PER_PAGE;
			r = absapi_items_page(&c, id, page, room, books + book_count, &n, &total);
			book_count += n;
			book_total = total;
			if (n < room || book_count >= total) {
				break;
			}
		}
	} else if (kind == REQ_BOOK) {
		r = absapi_item(&c, id, &book);
		if (r == ABSAPI_OK) {
			absapi_result_t p = absapi_progress(&c, id, &book_progress);
			if (p != ABSAPI_OK) {
				memset(&book_progress, 0, sizeof(book_progress)); // none yet, or unknown
			}
		}
	}
	finish(kind, r == ABSAPI_OK, r == ABSAPI_OK ? "" : why(r));
}

static void *worker_main(void *arg) {
	(void)arg;
	for (;;) {
		pthread_mutex_lock(&lock);
		while (pending == REQ_NONE) {
			pthread_cond_wait(&wake, &lock);
		}
		req_t kind = pending;
		char id[ABS_ID_MAX];
		snprintf(id, sizeof(id), "%s", pending_id);
		pending = REQ_NONE;
		pthread_mutex_unlock(&lock);
		do_request(kind, id);
	}
	return NULL;
}

static void request(req_t kind, const char *id) {
	pthread_mutex_lock(&lock);
	pending = kind;
	snprintf(pending_id, sizeof(pending_id), "%s", id ? id : "");
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
}

// ---------------------------------------------------------------------------
// Pages
// ---------------------------------------------------------------------------

static gui_config_t *config;
static lv_obj_t *libs_screen, *libs_list;
static lv_obj_t *books_screen, *books_list;
static lv_obj_t *book_screen, *book_list;
static unsigned seen_serial;
// Where the books are drawn: their own page, or -- for a server with a single
// library -- the app's first page, so Back from it leads straight home.
static lv_obj_t *books_target;

// The book on show, and the rows that change while it downloads.
static char shown_id[ABS_ID_MAX];
static char shown_library[ABS_ID_MAX];
static lv_obj_t *state_value;
static lv_obj_t *action_row;
static lv_obj_t *play_row;
static lv_obj_t *action_label;

// A dim line of text in a list: loading, empty, or why it failed.
static void list_message(lv_obj_t *list, const char *text) {
	lv_obj_clean(list);
	lv_obj_t *l = lv_label_create(list);
	lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(l, lv_pct(100));
	lv_obj_add_style(l, &theme_style_text_dim, 0);
	lv_label_set_text(l, text);
}

static void format_duration(double secs, char *out, size_t size) {
	long m = (long)(secs / 60 + 0.5);
	if (m >= 60) {
		snprintf(out, size, "%ldh %02ldm", m / 60, m % 60);
	} else {
		snprintf(out, size, "%ldm", m);
	}
}

// The books on the card, read once per redraw of the list: looking each book
// up on its own would read every sidecar once per row.
static char card_ids[MAX_BOOKS][ABS_ID_MAX];
static bool card_complete[MAX_BOOKS];
static int card_count;

// What a book's row says on the right: downloaded, downloading, or its length.
static void book_state(const absdl_status_t *dl, const char *item_id, double duration, char *out, size_t size) {
	if (dl->state == ABSDL_RUNNING && strcmp(dl->item_id, item_id) == 0) {
		int pct = dl->total > 0 ? (int)(dl->done * 100 / dl->total) : 0;
		snprintf(out, size, "%d%%", pct);
		return;
	}
	if (absdl_pending(item_id)) {
		snprintf(out, size, "%s", tr("abs_queued"));
		return;
	}
	for (int i = 0; i < card_count; i++) {
		if (strcmp(card_ids[i], item_id) == 0) {
			snprintf(out, size, "%s", card_complete[i] ? "\xE2\x9C\x93" : tr("abs_partial")); // check mark
			return;
		}
	}
	format_duration(duration, out, size);
}

static void book_row_cb(lv_event_t *e);

static void show_books(void) {
	lv_obj_t *books_list = books_target;
	lv_obj_clean(books_list);
	if (book_count == 0) {
		list_message(books_list, tr("abs_no_books"));
		return;
	}
	card_count = absdl_list(card_ids, card_complete, MAX_BOOKS);
	absdl_status_t dl;
	absdl_get_status(&dl);
	for (int i = 0; i < book_count; i++) {
		char state[32];
		book_state(&dl, books[i].id, books[i].duration, state, sizeof(state));
		lv_obj_t *value = NULL;
		lv_obj_t *row = settingsrow_add(books_list, books[i].title, &value, book_row_cb, (void *)(intptr_t)i);
		settingsrow_name_lines(row, 2);
		lv_label_set_text(value, state);
	}
	if (book_total > book_count) {
		char more[96];
		snprintf(more, sizeof(more), tr("abs_more_books"), book_total - book_count);
		lv_obj_t *l = lv_label_create(books_list);
		lv_obj_add_style(l, &theme_style_text_dim, 0);
		lv_label_set_text(l, more);
	}
}

static void open_books(const char *library_id, const char *name) {
	snprintf(shown_library, sizeof(shown_library), "%s", library_id);
	books_target = books_list;
	lv_label_set_text(settingsrow_page_title(books_screen), name);
	list_message(books_list, tr("abs_loading"));
	request(REQ_BOOKS, library_id);
	switch_screen(books_screen);
}

static void lib_row_cb(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	open_books(libs[i].id, libs[i].name);
}

static void show_libraries(void) {
	lv_obj_clean(libs_list);
	if (lib_count == 0) {
		list_message(libs_list, tr("abs_no_libraries"));
		return;
	}
	if (lib_count == 1) {
		// One library: its books on this page, with no library list to step
		// through on the way in or out.
		snprintf(shown_library, sizeof(shown_library), "%s", libs[0].id);
		books_target = libs_list;
		list_message(libs_list, tr("abs_loading"));
		request(REQ_BOOKS, libs[0].id);
		return;
	}
	for (int i = 0; i < lib_count; i++) {
		settingsrow_add(libs_list, libs[i].name, NULL, lib_row_cb, (void *)(intptr_t)i);
	}
}

// --- the book page ---

// Whether the book on show is on the card, read when the page opens, after a
// delete, and when its download stops -- not on every tick, which would read
// the card's sidecars several times a second.
static bool on_card, complete;
static absdl_state_t last_dl_state;

static void read_card_state(void) {
	char dir[1280];
	complete = false;
	on_card = absdl_find(shown_id, dir, sizeof(dir), &complete);
}

static void refresh_book_state(void) {
	if (!state_value || !shown_id[0]) {
		return;
	}
	char state[200];
	absdl_status_t dl;
	absdl_get_status(&dl);
	bool mine = strcmp(dl.item_id, shown_id) == 0;
	if (mine && dl.state != last_dl_state && dl.state != ABSDL_RUNNING) {
		read_card_state(); // a download of this book just stopped
	}
	last_dl_state = mine ? dl.state : ABSDL_IDLE;
	const char *action;
	if (mine && dl.state == ABSDL_RUNNING) {
		char got[16], all[16];
		snprintf(got, sizeof(got), "%lld", dl.done / (1024 * 1024));
		snprintf(all, sizeof(all), "%lld", dl.total / (1024 * 1024));
		snprintf(state, sizeof(state), tr("abs_downloading_mb"), got, all);
		action = "abs_cancel_download";
	} else if (absdl_pending(shown_id)) {
		snprintf(state, sizeof(state), "%s", tr("abs_queued"));
		action = "abs_cancel_download";
	} else if (on_card && complete) {
		snprintf(state, sizeof(state), "%s", tr("abs_on_card"));
		action = "abs_delete_download";
	} else {
		if (mine && dl.state == ABSDL_FAILED && dl.error[0]) {
			snprintf(state, sizeof(state), "%s", dl.error);
		} else {
			snprintf(state, sizeof(state), "%s", on_card ? tr("abs_partial") : tr("abs_not_downloaded"));
		}
		action = on_card ? "abs_resume_download" : "abs_download";
	}
	lv_label_set_text(state_value, state);
	lv_label_set_text(action_label, tr(action));
	if (play_row) {
		lv_obj_set_hidden(play_row, !(on_card && complete));
	}
}

// Plays the downloaded book from where it was left, as tapping it in the
// Audiobooks app does.
static void play_cb(lv_event_t *e) {
	(void)e;
	char dir[1280];
	static abs_book_t b;
	if (!absdl_find(shown_id, dir, sizeof(dir), NULL) || !absmap_load(dir, &b) || b.track_count == 0) {
		toast_error("abs_download_failed");
		return;
	}
	char first[1536], key[512];
	snprintf(first, sizeof(first), "%s/%s", dir, b.tracks[0].file);
	if (!audiobookdb_book_for_file(first, key, sizeof(key))) {
		toast_plain("abs_not_indexed_yet"); // the scan after the download is still running
		return;
	}
	char file[1536];
	double seconds = 0;
	if (!audiobook_resume_point(key, file, sizeof(file), &seconds)) {
		snprintf(file, sizeof(file), "%s", first);
		seconds = 0;
	}
	audiobooks_play_at(key, file, seconds);
	player_sheet_open(true);
}

static void do_delete(void *user) {
	(void)user;
	if (absdl_delete(shown_id)) {
		toast_success("abs_download_deleted");
	} else {
		toast_error("abs_cannot_delete");
	}
	read_card_state();
	refresh_book_state();
}

static void action_cb(lv_event_t *e) {
	(void)e;
	if (absdl_pending(shown_id)) {
		absdl_cancel(shown_id);
	} else if (on_card && complete) {
		confirm_show("abs_delete_download", tr("abs_delete_note"), "abs_delete", do_delete, NULL);
		return;
	} else if (!absdl_start(shown_id)) {
		toast_error("abs_download_failed");
	}
	refresh_book_state();
}

static void show_book(void) {
	lv_obj_clean(book_list);
	lv_label_set_text(settingsrow_page_title(book_screen), book.title);
	lv_obj_t *value = NULL;

	settingsrow_add(book_list, "abs_author", &value, NULL, NULL);
	lv_label_set_text(value, book.author[0] ? book.author : "\xE2\x80\x94");

	char text[96];
	format_duration(book.duration, text, sizeof(text));
	settingsrow_add(book_list, "abs_length", &value, NULL, NULL);
	lv_label_set_text(value, text);

	settingsrow_add(book_list, "abs_progress", &value, NULL, NULL);
	if (book_progress.is_finished) {
		snprintf(text, sizeof(text), "%s", tr("audiobook_finished"));
	} else if (book_progress.found && book.duration > 0) {
		char at[32];
		format_duration(book_progress.current_time, at, sizeof(at));
		snprintf(text, sizeof(text), "%s (%d%%)", at, (int)(book_progress.current_time * 100 / book.duration));
	} else {
		snprintf(text, sizeof(text), "%s", tr("abs_not_started"));
	}
	lv_label_set_text(value, text);

	settingsrow_add(book_list, "abs_download_state", &state_value, NULL, NULL);
	lv_label_set_long_mode(state_value, LV_LABEL_LONG_DOT);
	lv_obj_set_style_max_width(state_value, lv_pct(60), 0);
	play_row = settingsrow_action(book_list, "abs_play", play_cb, NULL);
	action_row = settingsrow_action(book_list, "abs_download", action_cb, NULL);
	action_label = settingsrow_name_label(action_row);

	lv_obj_t *note = lv_label_create(book_list);
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(note, lv_pct(100));
	lv_obj_add_style(note, &theme_style_text_dim, 0);
	lv_label_set_text(note, tr("abs_book_note"));
	read_card_state();
	refresh_book_state();
}

static void book_row_cb(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	snprintf(shown_id, sizeof(shown_id), "%s", books[i].id);
	state_value = NULL;
	play_row = NULL;
	lv_label_set_text(settingsrow_page_title(book_screen), books[i].title);
	list_message(book_list, tr("abs_loading"));
	request(REQ_BOOK, books[i].id);
	switch_screen(book_screen);
}

// --- "server is ahead": the question, from whichever screen is showing ---

static unsigned offer_shown;
static bool offer_open;
static abssync_offer_t offer_now;

static void format_clock(double secs, char *out, size_t size) {
	long s = (long)(secs + 0.5);
	snprintf(out, size, "%ld:%02ld:%02ld", s / 3600, (s / 60) % 60, s % 60);
}

static void jump_cb(void *user) {
	(void)user;
	static abs_book_t b;
	int track = 0;
	double secs = 0;
	char key[512];
	if (absmap_load(offer_now.dir, &b) && absmap_from_book(&b, offer_now.server_pos, &track, &secs)) {
		char file[1536];
		snprintf(file, sizeof(file), "%s/%s", offer_now.dir, b.tracks[track].file);
		if (audiobookdb_book_for_file(file, key, sizeof(key))) {
			audiobooks_play_at(key, file, secs);
		}
	}
	abssync_answer(true);
}

static void offer_tick(void) {
	abssync_offer_t o;
	if (!abssync_offer(&o)) {
		offer_open = false;
		return;
	}
	if (o.serial != offer_shown) {
		offer_shown = o.serial;
		offer_now = o;
		offer_open = true;
		char at[32], message[512];
		format_clock(o.server_pos, at, sizeof(at));
		snprintf(message, sizeof(message), tr("abs_jump_note"), o.title, at);
		confirm_show("abs_jump_title", message, "abs_jump", jump_cb, NULL);
		return;
	}
	// Dismissed without jumping: the player's place stands.
	if (offer_open && !confirm_is_open()) {
		offer_open = false;
		abssync_answer(false);
	}
}

static void tick_cb(lv_timer_t *t) {
	(void)t;
	offer_tick();
	pthread_mutex_lock(&lock);
	bool fresh = serial != seen_serial;
	seen_serial = serial;
	req_t kind = done_kind;
	bool ok = done_ok;
	char error[200];
	snprintf(error, sizeof(error), "%s", done_error);
	pthread_mutex_unlock(&lock);

	if (fresh) {
		lv_obj_t *list = kind == REQ_LIBRARIES ? libs_list : kind == REQ_BOOKS ? books_target : book_list;
		if (!ok) {
			list_message(list, error);
		} else if (kind == REQ_LIBRARIES) {
			show_libraries();
		} else if (kind == REQ_BOOKS) {
			show_books();
		} else if (kind == REQ_BOOK) {
			show_book();
		}
	}
	if (lv_screen_active() == book_screen) {
		refresh_book_state();
	}
}

static void books_loaded_cb(lv_event_t *e) {
	// Coming back from a book: the badges may have changed. Only for the page
	// the books are on.
	if (lv_event_get_target(e) == lv_obj_get_screen(books_target) && book_count > 0) {
		show_books();
	}
}

static void settings_cb(lv_event_t *e) {
	(void)e;
	switch_screen(abssettings_screen());
}

// The settings, from the app's first page: a gear in the top right corner, as
// the Audiobooks page has.
static void settings_button(lv_obj_t *screen) {
	lv_obj_t *button = lv_btn_create(screen);
	lv_obj_set_size(button, 56, 56);
	lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(button, 0, 0);
	lv_obj_set_style_shadow_width(button, 0, 0);
	lv_obj_set_style_pad_all(button, 0, 0);
	lv_obj_align(button, LV_ALIGN_TOP_RIGHT, -config->padding, config->padding + config->top_bar_height);
	lv_obj_add_event_cb(button, settings_cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *icon = lv_image_create(button);
	lv_image_set_src(icon, &icon_music_settings);
	lv_obj_add_style(icon, &theme_style_icon, 0);
	lv_obj_center(icon);
}

#ifdef HOST_BUILD
static void test_book_cb(lv_timer_t *t) {
	(void)t;
	int n = atoi(getenv("SONIX_ABS_OPEN_BOOK"));
	if (n >= 0 && n < book_count) {
		lv_obj_t *row = lv_obj_get_child(books_target, n);
		if (row) {
			lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
		}
	}
}

static void test_open_cb(lv_timer_t *t) {
	(void)t;
	abspage_open();
	if (getenv("SONIX_ABS_OPEN_BOOK")) {
		lv_timer_set_repeat_count(lv_timer_create(test_book_cb, 4000, NULL), 1);
	}
}
#endif

static lv_obj_t *build_list_page(lv_obj_t **list_out, const char *title) {
	lv_obj_t *screen = lv_obj_create(NULL);
	*list_out = settingsrow_page(screen, config, title);
	switcher_attach_back_gesture(screen);
	return screen;
}

void abspage_init(gui_config_t *cfg) {
	config = cfg;
	libs_screen = build_list_page(&libs_list, "audiobookshelf");
	books_screen = build_list_page(&books_list, "audiobookshelf");
	book_screen = build_list_page(&book_list, "audiobookshelf");
	books_target = books_list;
	settings_button(libs_screen);
	lv_obj_add_event_cb(books_screen, books_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(libs_screen, books_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_timer_create(tick_cb, TICK_MS, NULL);

	pthread_t thread;
	if (pthread_create(&thread, NULL, worker_main, NULL) == 0) {
		pthread_detach(thread);
		worker_started = true;
	}
#ifdef HOST_BUILD
	// Test hook for the simulator run headless: opens the server's books
	// shortly after start, and SONIX_ABS_OPEN_BOOK=<n> the n-th book's page
	// after that, so screenshots can be taken without tapping.
	if (getenv("SONIX_ABS_OPEN")) {
		lv_timer_set_repeat_count(lv_timer_create(test_open_cb, 1500, NULL), 1);
	}
#endif
}

void abspage_open(void) {
	abs_status_t st;
	abs_get_status(&st);
	if (!worker_started || !st.enabled || !st.server[0] || !st.has_key) {
		toast_plain("abs_set_up_first");
		switch_screen(abssettings_screen());
		return;
	}
	list_message(libs_list, tr("abs_loading"));
	request(REQ_LIBRARIES, NULL);
	switch_screen(libs_screen);
}
