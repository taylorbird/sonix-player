#include "abssettings.h"

#include <stdio.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/keyboard.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/abs/abs.h"
#include "src/system/abs/abssync.h"
#include "src/system/core/lang.h"

#define TICK_MS 1000

static lv_obj_t *page_screen;
static lv_obj_t *enabled_switch;
static lv_obj_t *server_value;
static lv_obj_t *key_value;
static lv_obj_t *account_value;
static lv_obj_t *status_value;
static lv_obj_t *queued_value;
static lv_obj_t *note_label;

// One entry screen per value: the server URL and the API key.
typedef struct {
	lv_obj_t *screen;
	lv_obj_t *field;
	keyboard_t *keyboard;
} entry_t;

static entry_t server_entry, key_entry;

static unsigned seen_checks;
static bool waiting_for_check;

lv_obj_t *abssettings_screen(void) { return page_screen; }

static const char *state_text(const abs_status_t *st) {
	switch (st->state) {
	case ABS_STATE_UNAVAILABLE:
		return tr("abs_unavailable");
	case ABS_STATE_OFF:
		return tr("lastfm_state_off");
	case ABS_STATE_NOT_SET_UP:
		return tr("abs_not_set_up");
	case ABS_STATE_CHECKING:
		return tr("abs_checking");
	case ABS_STATE_CONNECTED:
		return tr("connected");
	case ABS_STATE_KEY_REJECTED:
		return tr("abs_key_rejected");
	case ABS_STATE_UNREACHABLE:
		return st->detail[0] ? st->detail : tr("abs_unreachable");
	}
	return "";
}

static void refresh(void) {
	abs_status_t st;
	abs_get_status(&st);
	if (st.enabled) {
		lv_obj_add_state(enabled_switch, LV_STATE_CHECKED);
	} else {
		lv_obj_remove_state(enabled_switch, LV_STATE_CHECKED);
	}
	lv_label_set_text(server_value, st.server[0] ? st.server : tr("abs_not_set"));
	lv_label_set_text(key_value, st.has_key ? tr("abs_key_saved") : tr("abs_not_set"));
	lv_label_set_text(account_value, st.user[0] ? st.user : "\xE2\x80\x94");
	lv_label_set_text(status_value, state_text(&st));
	lv_label_set_text_fmt(queued_value, "%d", abssync_queued());
	lv_label_set_text(note_label, st.insecure ? tr("abs_note_http") : tr("abs_note"));
}

static void open_entry(entry_t *e, const char *text) {
	lv_textarea_set_text(e->field, text ? text : "");
	keyboard_reset(e->keyboard);
	keyboard_set_field(e->keyboard, e->field);
	lv_obj_add_state(e->field, LV_STATE_FOCUSED);
	keyboard_show_caret(e->field, true);
	switch_screen(e->screen);
}

static void start_check(void) {
	waiting_for_check = true;
	toast_busy("abs_checking");
	abs_check();
}

static void enabled_cb(lv_event_t *e) {
	(void)e;
	bool on = lv_obj_has_state(enabled_switch, LV_STATE_CHECKED);
	abs_set_enabled(on);
	abs_status_t st;
	abs_get_status(&st);
	if (on && !st.server[0]) {
		open_entry(&server_entry, "");
	} else if (on && !st.has_key) {
		open_entry(&key_entry, "");
	}
	refresh();
}

static void server_cb(lv_event_t *e) {
	(void)e;
	abs_status_t st;
	abs_get_status(&st);
	open_entry(&server_entry, st.server[0] ? st.server : "https://");
}

static void do_forget_key(void *user) {
	(void)user;
	abs_clear_key();
	toast_success("abs_key_removed");
	refresh();
}

static void key_cb(lv_event_t *e) {
	(void)e;
	abs_status_t st;
	abs_get_status(&st);
	if (st.has_key) {
		confirm_show("abs_remove_key", tr("abs_remove_key_note"), "abs_remove", do_forget_key, NULL);
		return;
	}
	open_entry(&key_entry, "");
}

static void load_sd_cb(lv_event_t *e) {
	(void)e;
	if (!abs_load_key_from_sd()) {
		toast_error("abs_no_key_file");
		return;
	}
	toast_success("abs_key_saved");
	refresh();
	abs_status_t st;
	abs_get_status(&st);
	if (st.enabled && st.server[0]) {
		start_check();
	}
}

static void test_cb(lv_event_t *e) {
	(void)e;
	abs_status_t st;
	abs_get_status(&st);
	if (!st.enabled) {
		toast_error("abs_turn_on_first");
		return;
	}
	if (!st.server[0] || !st.has_key) {
		toast_error("abs_not_set_up");
		return;
	}
	start_check();
}

static void loaded_cb(lv_event_t *e) {
	(void)e;
	refresh();
}

static void build_page(gui_config_t *cfg) {
	page_screen = lv_obj_create(NULL);
	lv_obj_t *container = settingsrow_page(page_screen, cfg, "audiobookshelf");

	settingsrow_toggle(container, "abs_enabled", &enabled_switch, enabled_cb);
	settingsrow_add(container, "abs_server", &server_value, server_cb, NULL);
	settingsrow_add(container, "abs_api_key", &key_value, key_cb, NULL);
	settingsrow_action(container, "abs_load_key_sd", load_sd_cb, NULL);
	settingsrow_action(container, "abs_test_connection", test_cb, NULL);
	settingsrow_add(container, "abs_account", &account_value, NULL, NULL);
	settingsrow_add(container, "lastfm_status", &status_value, NULL, NULL);
	settingsrow_add(container, "abs_queued_sessions", &queued_value, NULL, NULL);

	lv_obj_t *values[] = {server_value, key_value, account_value, status_value};
	for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
		lv_label_set_long_mode(values[i], LV_LABEL_LONG_DOT);
		lv_obj_set_style_max_width(values[i], lv_pct(60), 0);
		lv_obj_set_height(values[i], lv_font_get_line_height(&font_ui_24));
	}

	note_label = lv_label_create(container);
	lv_label_set_long_mode(note_label, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(note_label, lv_pct(100));
	lv_obj_add_style(note_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(note_label, &font_ui_22, 0);

	lv_obj_add_event_cb(page_screen, loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	switcher_attach_back_gesture(page_screen);
}

static void server_focus_cb(lv_event_t *e) {
	(void)e;
	keyboard_set_field(server_entry.keyboard, server_entry.field);
	lv_obj_add_state(server_entry.field, LV_STATE_FOCUSED);
	keyboard_show_caret(server_entry.field, true);
}

static void key_focus_cb(lv_event_t *e) {
	(void)e;
	keyboard_set_field(key_entry.keyboard, key_entry.field);
	lv_obj_add_state(key_entry.field, LV_STATE_FOCUSED);
	keyboard_show_caret(key_entry.field, true);
}

static void after_entry(void) {
	back_btn_cb(NULL);
	refresh();
	abs_status_t st;
	abs_get_status(&st);
	if (st.enabled && st.server[0] && st.has_key) {
		start_check();
	} else if (st.enabled && !st.has_key) {
		open_entry(&key_entry, "");
	}
}

static void server_accept_cb(lv_event_t *e) {
	(void)e;
	if (!abs_set_server(lv_textarea_get_text(server_entry.field))) {
		toast_error("abs_bad_server");
		return;
	}
	after_entry();
}

static void key_accept_cb(lv_event_t *e) {
	(void)e;
	const char *k = lv_textarea_get_text(key_entry.field);
	bool ok = abs_set_key(k);
	lv_textarea_set_text(key_entry.field, "");
	if (!ok) {
		toast_error("abs_key_required");
		return;
	}
	after_entry();
}

static void build_entry(entry_t *e, gui_config_t *cfg, const char *title, const char *placeholder, const char *note_tag, lv_event_cb_t focus_cb, lv_event_cb_t accept_cb) {
	e->screen = lv_obj_create(NULL);
	lv_obj_add_style(e->screen, &theme_style_screen, 0);
	settingsrow_title(e->screen, cfg, title);
	int top = settingsrow_content_top(cfg);

	e->field = lv_textarea_create(e->screen);
	lv_textarea_set_one_line(e->field, true);
	lv_textarea_set_placeholder_text(e->field, tr(placeholder));
	lv_obj_set_size(e->field, cfg->screen_width - 2 * cfg->padding, 62);
	lv_obj_set_scrollbar_mode(e->field, LV_SCROLLBAR_MODE_OFF);
	lv_obj_align(e->field, LV_ALIGN_TOP_LEFT, cfg->padding, top);
	lv_obj_add_style(e->field, &theme_style_card, 0);
	lv_obj_set_style_radius(e->field, 12, 0);
	lv_obj_set_style_border_width(e->field, 0, 0);
	lv_obj_set_style_shadow_width(e->field, 0, 0);
	lv_obj_set_style_pad_all(e->field, 14, 0);
	lv_obj_set_style_text_font(e->field, &font_ui_24, 0);
	keyboard_style_caret(e->field);
	lv_obj_add_event_cb(e->field, focus_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *note = lv_label_create(e->screen);
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(note, cfg->screen_width - 2 * cfg->padding);
	lv_obj_align(note, LV_ALIGN_TOP_LEFT, cfg->padding, top + 78);
	lv_obj_add_style(note, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(note, &font_ui_18, 0);
	lv_label_set_text(note, tr(note_tag));

	e->keyboard = keyboard_create(e->screen, cfg->screen_width, 316, e->field, NULL, "ok", accept_cb, NULL);
	switcher_attach_back_gesture(e->screen);
}

static void check_finished(const abs_status_t *st) {
	if (!waiting_for_check) {
		return;
	}
	waiting_for_check = false;
	toast_busy_end();
	if (st->state == ABS_STATE_CONNECTED) {
		toast_success("connected");
	} else {
		toast_error(state_text(st));
	}
}

static void tick_cb(lv_timer_t *t) {
	(void)t;
	abs_status_t st;
	abs_get_status(&st);
	if (st.checks != seen_checks) {
		seen_checks = st.checks;
		check_finished(&st);
	}
	if (lv_screen_active() == page_screen) {
		refresh();
	}
}

void abssettings_init(gui_config_t *cfg) {
	build_page(cfg);
	build_entry(&server_entry, cfg, "abs_server", "abs_server_placeholder", "abs_server_note", server_focus_cb, server_accept_cb);
	build_entry(&key_entry, cfg, "abs_api_key", "abs_api_key", "abs_key_note", key_focus_cb, key_accept_cb);

	abs_status_t st;
	abs_get_status(&st);
	seen_checks = st.checks;
	refresh();
	lv_timer_create(tick_cb, TICK_MS, NULL);
}
