#include "test.h"

#include "src/system/abs/absparse.h"

static void test_libraries(void) {
	char *j = read_fixture("libraries.json");
	abs_library_t libs[8];
	int n = absparse_libraries(j, libs, 8);
	CHECK(n == 2); // the podcast library is skipped
	CHECK_STR(libs[0].id, "lib_c1u6t4p45c35rf0nzd");
	CHECK_STR(libs[0].name, "Audiobooks");
	CHECK_STR(libs[1].name, "Kids \xc3\xa9 Stories");
	CHECK(absparse_libraries(j, libs, 1) == 1);
	CHECK(absparse_libraries("not json", libs, 8) == -1);
	free(j);
}

static void test_items_page(void) {
	char *j = read_fixture("items_page.json");
	abs_item_summary_t items[4];
	int total = 0;
	int n = absparse_items_page(j, items, 4, &total);
	CHECK(n == 2);
	CHECK(total == 137);
	CHECK_STR(items[0].id, "li_8gch9ve09orgn4fdz8");
	CHECK_STR(items[0].title, "Wizards First Rule");
	CHECK_STR(items[0].author, "Terry Goodkind");
	CHECK_NEAR(items[0].duration, 12000.946);
	CHECK(items[0].size == 268824228);
	CHECK_STR(items[1].title, "Short \"Quoted\" Book");
	CHECK(absparse_items_page("{}", items, 4, &total) == -1);
	free(j);
}

static void test_item(void) {
	char *j = read_fixture("item_expanded.json");
	abs_book_t b;
	CHECK(absparse_item(j, "https://abs.example.org", &b));
	CHECK_STR(b.server, "https://abs.example.org");
	CHECK_STR(b.item_id, "li_8gch9ve09orgn4fdz8");
	CHECK_STR(b.library_id, "lib_c1u6t4p45c35rf0nzd");
	CHECK_STR(b.title, "Wizards First Rule");
	CHECK_STR(b.author, "Terry Goodkind");
	CHECK_NEAR(b.duration, 12000.946);
	CHECK(b.size == 268824228);
	CHECK(!b.complete);
	CHECK(b.track_count == 2);
	CHECK(b.tracks[0].index == 1);
	CHECK_STR(b.tracks[0].ino, "649644248522215267"); // sent as a bare number; kept digit for digit
	CHECK_STR(b.tracks[0].file, "01 - Part 1.mp3");
	CHECK_NEAR(b.tracks[0].start_offset, 0);
	CHECK_NEAR(b.tracks[0].duration, 7000.446);
	CHECK_STR(b.tracks[1].ino, "649644248522215268");
	CHECK_STR(b.tracks[1].file, "02 - Part 2.mp3");
	CHECK_NEAR(b.tracks[1].start_offset, 7000.446);
	CHECK(!absparse_item("[]", "x", &b));
	free(j);
}

static void test_progress(void) {
	char *j = read_fixture("progress.json");
	abs_progress_t p;
	CHECK(absparse_progress(j, &p));
	CHECK(p.found);
	CHECK_NEAR(p.current_time, 5100.25);
	CHECK_NEAR(p.duration, 12000.946);
	CHECK(!p.is_finished);
	CHECK(p.last_update_ms == 1766150000123LL);
	CHECK(!absparse_progress("nope", &p));
	free(j);
}

static void test_local_all_reply(void) {
	char *j = read_fixture("local_all_reply.json");
	abs_sync_result_t r[4];
	int n = absparse_local_all_reply(j, r, 4);
	CHECK(n == 3);
	CHECK_STR(r[0].id, "0f8e5a3c-1b2d-4e5f-8a9b-0c1d2e3f4a5b");
	CHECK(r[0].success && r[0].progress_synced);
	CHECK(r[1].success && !r[1].progress_synced);
	CHECK(!r[2].success);
	CHECK(r[2].status == 404);
	free(j);
}

// Numbers are padded to the width of the largest one, so the files sort by
// name in playing order: 009, 010, 100, never 10, 100, 11.
static void test_item_numbering(void) {
	static char json[64 * 1024];
	int n = snprintf(json, sizeof(json), "{\"id\":\"li_1\",\"libraryId\":\"lib_1\",\"media\":{\"metadata\":{\"title\":\"T\"},\"duration\":120,\"audioFiles\":[");
	for (int i = 1; i <= 120; i++) {
		n += snprintf(json + n, sizeof(json) - n, "%s{\"index\":%d,\"ino\":\"%d\",\"metadata\":{\"filename\":\"p%d.mp3\"}}", i > 1 ? "," : "", i, 1000 + i, i);
	}
	n += snprintf(json + n, sizeof(json) - n, "],\"tracks\":[");
	for (int i = 1; i <= 120; i++) {
		n += snprintf(json + n, sizeof(json) - n, "%s{\"index\":%d,\"startOffset\":%d,\"duration\":1}", i > 1 ? "," : "", i, i - 1);
	}
	snprintf(json + n, sizeof(json) - n, "]}}");
	static abs_book_t b;
	CHECK(absparse_item(json, "s", &b));
	CHECK(b.track_count == 120);
	CHECK_STR(b.tracks[0].file, "001 - p1.mp3");
	CHECK_STR(b.tracks[9].file, "010 - p10.mp3");
	CHECK_STR(b.tracks[119].file, "120 - p120.mp3");
	for (int i = 1; i < b.track_count; i++) {
		CHECK(strcmp(b.tracks[i - 1].file, b.tracks[i].file) < 0);
	}
}

int main(void) {
	test_item_numbering();
	test_libraries();
	test_items_page();
	test_item();
	test_progress();
	test_local_all_reply();
	return t_report(__FILE__);
}
