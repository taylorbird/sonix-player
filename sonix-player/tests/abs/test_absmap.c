#include "test.h"

#include "src/system/abs/absmap.h"

static void three_tracks(abs_book_t *b) {
	memset(b, 0, sizeof(*b));
	snprintf(b->server, sizeof(b->server), "https://abs.example.org");
	snprintf(b->item_id, sizeof(b->item_id), "li_8gch9ve09orgn4fdz8");
	snprintf(b->library_id, sizeof(b->library_id), "lib_c1u6t4p45c35rf0nzd");
	snprintf(b->title, sizeof(b->title), "A \"Quoted\" Title");
	snprintf(b->author, sizeof(b->author), "Ann Author");
	b->duration = 330;
	b->size = 123456789;
	b->complete = true;
	b->track_count = 3;
	const char *files[] = {"01 - a.mp3", "02 - b.mp3", "03 - c.mp3"};
	const double off[] = {0, 100, 250}, dur[] = {100, 150, 80};
	for (int i = 0; i < 3; i++) {
		b->tracks[i].index = i + 1;
		snprintf(b->tracks[i].ino, sizeof(b->tracks[i].ino), "6496442485222152%02d", i);
		snprintf(b->tracks[i].file, sizeof(b->tracks[i].file), "%s", files[i]);
		b->tracks[i].start_offset = off[i];
		b->tracks[i].duration = dur[i];
	}
}

static void test_to_book(void) {
	abs_book_t b;
	three_tracks(&b);
	CHECK_NEAR(absmap_to_book(&b, "01 - a.mp3", 0), 0);
	CHECK_NEAR(absmap_to_book(&b, "02 - b.mp3", 10), 110);
	CHECK_NEAR(absmap_to_book(&b, "/mnt/sd/Audiobooks/x/03 - c.mp3", 5.5), 255.5);
	CHECK(absmap_to_book(&b, "nope.mp3", 1) < 0);
}

static void test_from_book(void) {
	abs_book_t b;
	three_tracks(&b);
	int t = -1;
	double s = -1;
	CHECK(absmap_from_book(&b, 0, &t, &s));
	CHECK(t == 0);
	CHECK_NEAR(s, 0);
	CHECK(absmap_from_book(&b, 260, &t, &s));
	CHECK(t == 2);
	CHECK_NEAR(s, 10);
	CHECK(absmap_from_book(&b, 100, &t, &s)); // exactly on a boundary: the later track
	CHECK(t == 1);
	CHECK_NEAR(s, 0);
	CHECK(absmap_from_book(&b, 9999, &t, &s));
	CHECK(t == 2);
	CHECK_NEAR(s, 80);
	CHECK(absmap_from_book(&b, -5, &t, &s));
	CHECK(t == 0);
	CHECK_NEAR(s, 0);
	abs_book_t empty;
	memset(&empty, 0, sizeof(empty));
	CHECK(!absmap_from_book(&empty, 10, &t, &s));
}

static void test_round_trip(void) {
	abs_book_t b, back;
	three_tracks(&b);
	const char *dir = test_tmpdir();
	CHECK(dir != NULL);
	CHECK(absmap_save(dir, &b));
	memset(&back, 0, sizeof(back));
	CHECK(absmap_load(dir, &back));
	CHECK_STR(back.server, b.server);
	CHECK_STR(back.item_id, b.item_id);
	CHECK_STR(back.library_id, b.library_id);
	CHECK_STR(back.title, b.title);
	CHECK_STR(back.author, b.author);
	CHECK_NEAR(back.duration, 330);
	CHECK(back.size == 123456789);
	CHECK(back.complete);
	CHECK(back.track_count == 3);
	CHECK_STR(back.tracks[1].ino, "649644248522215201");
	CHECK_STR(back.tracks[2].file, "03 - c.mp3");
	CHECK(back.tracks[2].index == 3);
	CHECK_NEAR(back.tracks[2].start_offset, 250);
	CHECK_NEAR(back.tracks[1].duration, 150);
	abs_book_t none;
	CHECK(!absmap_load("/nonexistent-dir-for-test", &none));
}

static void test_safe_name(void) {
	char out[64];
	absmap_safe_name("61 Hours: A Reacher Novel", "x", out, sizeof(out));
	CHECK_STR(out, "61 Hours_ A Reacher Novel");
	absmap_safe_name("AC/DC \\ \"Live\" <1> | *?", "x", out, sizeof(out));
	CHECK_STR(out, "AC_DC _ _Live_ _1_ _ __");
	absmap_safe_name("  ..trailing dots and spaces.. ", "x", out, sizeof(out));
	CHECK_STR(out, "trailing dots and spaces");
	absmap_safe_name("", "Unknown", out, sizeof(out));
	CHECK_STR(out, "Unknown");
	absmap_safe_name(" . ", "Unknown", out, sizeof(out));
	CHECK_STR(out, "Unknown");
	absmap_safe_name("Caf\xc3\xa9 \xe2\x80\x93 Ol\xc3\xa9", "x", out, sizeof(out)); // UTF-8 kept
	CHECK_STR(out, "Caf\xc3\xa9 \xe2\x80\x93 Ol\xc3\xa9");
	// Cut to fit without splitting a UTF-8 sequence: 5 bytes of room, so the
	// second two-byte character does not fit and must not be half kept.
	char small[6];
	absmap_safe_name("ab\xc3\xa9\xc3\xa9", "x", small, sizeof(small));
	CHECK_STR(small, "ab\xc3\xa9");
	absmap_safe_name("tab\there\x01", "x", out, sizeof(out));
	CHECK_STR(out, "tab_here_");
}

static void test_book_dir(void) {
	abs_book_t b;
	three_tracks(&b);
	char dir[512];
	CHECK(absmap_book_dir("/mnt/sd_0/Audiobooks/Audiobookshelf", &b, dir, sizeof(dir)));
	CHECK_STR(dir, "/mnt/sd_0/Audiobooks/Audiobookshelf/Ann Author/A _Quoted_ Title");
	b.author[0] = '\0';
	CHECK(absmap_book_dir("/r", &b, dir, sizeof(dir)));
	CHECK_STR(dir, "/r/Unknown author/A _Quoted_ Title");
}

int main(void) {
	test_safe_name();
	test_book_dir();
	test_to_book();
	test_from_book();
	test_round_trip();
	return t_report(__FILE__);
}
