# Audiobookshelf Support Implementation Plan

**Goal:** Browse an Audiobookshelf server from Sonix Player, download books to the SD card, play them with the existing audiobook player, and sync listening progress and finished state back to the server.

**Architecture:** A new `src/system/abs/` module talks to the server with the existing `http.c` and `json.c`. Books are downloaded file by file into `Audiobooks/Audiobookshelf/<Author>/<Title>/`, where the existing `audiobookdb` scanner and `audiobook.c` player handle them unchanged. A `.abs.json` sidecar in each book folder links it to the server item and maps "file + seconds" (Sonix's position model) to "seconds into the book" (the server's). Listening is recorded as local playback sessions, queued on disk, and uploaded with `POST /api/session/local-all` when Wi-Fi is up. The server only applies a session's position when it is newer than the progress it holds, so the newest update wins without client-side conflict logic.

## Status (2026-12-30)

Working on the R1 (build `3e6a0f6`): settings, browsing, downloads, and sync in both directions.

- [x] Task 0: dev container, plus `tools/dev/build-target.sh` for device builds (on a Docker volume: the toolchain's glibc needs a case-sensitive filesystem)
- [x] Tasks 1–4: harness, sidecar and mapping, parsing, session queue (`make abs-test`)
- [x] Task 5: HTTP client, plus `make abs-probe` against a real server
- [x] Task 6: settings (key typed, or read from `audiobookshelf-key.txt` on the card)
- [x] Task 7: downloads with Range resume
- [x] Tasks 8–9: session tracker, upload, pull
- [x] Task 10: browsing
- [ ] Task 11: housekeeping (sign-out drops the queue)
- [ ] Task 12: the end-to-end list below, on the R1

Changed from the plan:
- Audiobookshelf is its own app in the home screen's Audiobooks slot. The Audiobooks app moved to More, whose grid now scrolls past six tiles. A downloaded book's page has Play.
- A book starting to play reads the server's place first. If it is newer than this player's last change and 30 s or more away, the player asks "Continue from the server?", and records nothing until answered.
- Sessions are uploaded newest first: the server stamps the progress a session creates with its own clock.
- Folder book files are numbered to the width of the largest track number (`001`…`180`).
- No midnight split of sessions yet.

**Tech Stack:** C (gnu11), LVGL 9.6, `src/system/net/http.c` (OpenSSL TLS), `src/system/core/json.c`, pthreads, SQLite via `audiobookdb`. Audiobookshelf server **v2.26.0 or newer** (API keys).

---

## Ground rules for the executor

- Read `README.md` and the Contributing section of https://sonix-os.dev/guide/ before starting. Format with `sonix-player/.clang-format`. Add no new build warnings.
- Every new UI string goes into **all 12 language files for both players**: `sonix-packer/assets/R1/usr/resource/sonix/language/*.ini` and `sonix-packer/assets/R3PII/usr/resource/sonix/language/*.ini`. Use English text in the non-English files when no translation is available, following what existing untranslated keys do.
- Follow `src/system/listenbrainz/listenbrainz.c` as the house pattern for: a secret saved to a file in the config directory (`build_paths`, `load_session`, write-to-tmp-then-rename), a worker thread woken by a condition variable, an on-disk queue, and a `*_network_wanted()` hook.
- Commit after each task with a message that says what changed. Do not name other client apps in commits, code or docs; describe behaviour in this project's own words.
- Never commit API keys, server URLs, or HiBy firmware files.

## Server API used (all under `Authorization: Bearer <api key>`)

| Purpose | Request | Notes |
|---|---|---|
| Check key | `GET /api/me` | 200 with `{id, username, mediaProgress:[...]}` |
| Libraries | `GET /api/libraries` | `{libraries:[{id,name,mediaType}]}`; keep `mediaType=="book"` |
| Books | `GET /api/libraries/:id/items?limit=50&page=N&sort=media.metadata.title` | `page` is 0-based; `{results:[...], total}` |
| Book detail | `GET /api/items/:id?expanded=1` | `media.metadata.{title,authorName}`, `media.duration`, `media.tracks[]{index,startOffset,duration,metadata.filename}`, `media.audioFiles[]{index,ino,metadata.filename}`, `media.chapters[]` |
| Cover | `GET /api/items/:id/cover?width=400&format=jpeg` | no auth needed |
| Download file | `GET /api/items/:id/file/:ino/download` | `ino` is an ~18-digit string; keep it as a string. Send `Range: bytes=N-` to resume (verify 206 in Task 12) |
| Progress (pull) | `GET /api/me/progress/:itemId` | `{currentTime, duration, isFinished, lastUpdate (ms)}`; 404 = none |
| Sessions (push) | `POST /api/session/local-all` | body `{sessions:[...], deviceInfo:{...}}`; reply `{results:[{id,success,progressSynced,error?}]}` |

Server behaviour to rely on (checked against v2.38.0 on 2026-12-21 with `make abs-probe`):
- Re-sending a session with the same `id` updates it (upsert).
- Progress is updated only if the stored progress `updatedAt` <= the session's `updatedAt`. Listening time is recorded either way.
- On an update, the progress takes the session's `updatedAt` as its own.
- **When a book has no progress yet, the session that creates it is stamped with the server's clock**, not the session's `updatedAt`. Older sessions sent after it are ignored. So upload newest first (`abssession_sort_for_upload`).
- Newest-wins compares the R1's clock with the server's and other devices'. A wrong R1 clock breaks it, so do not record sessions until the clock is set (Task 8).
- A session whose `currentTime` reaches the end marks the book finished (the library's "mark as finished" rule).
- A newer session at an earlier position clears the finished flag. That is why Task 8 only records sessions after real playback.

## Files

```
sonix-player/src/system/abs/
  absmap.c/.h       sidecar load/save + position mapping          (pure, tested)
  absparse.c/.h     JSON responses -> structs                     (pure, tested)
  abssession.c/.h   session accumulation, queue, JSON payload     (pure + file IO, tested)
  absapi.c/.h       HTTP calls (wraps http_request)
  absdl.c/.h        download worker
  abssync.c/.h      sync worker, progress pull, network_wanted
sonix-player/src/gui/settings/abssettings.c/.h   server URL + API key
sonix-player/src/gui/library/abspage.c/.h        libraries -> books -> book detail
sonix-player/tests/abs/                          host unit tests + JSON fixtures
```

SD/config layout:
- `<sd>/Audiobooks/Audiobookshelf/<Author>/<Title>/<NN> - <filename>` plus `.abs.json`
- `<config dir>/audiobookshelf.key` (API key, mode 0600)
- `<config dir>/audiobookshelf.sessions` (queued sessions, one JSON object per line)
- `<config dir>/audiobookshelf.progress` (per item: `itemId lastUpdateMs`, the time of the last local position change)
- main config section `[audiobookshelf]`: `server=`, `enabled=`

---

## Task 0: Build environments

**Files:** create `sonix-player/tools/dev/Dockerfile`, create `sonix-player/tools/dev/README.md`.

The host simulator links ALSA (`-lasound`, Makefile line 153), so it only builds on Linux. Pure-logic tests (Tasks 1–4) build natively on macOS.

1. Dockerfile based on `debian:bookworm`, installing the Debian/Ubuntu package list from the README's simulator section plus `build-essential git pkg-config`.
2. Build and run the simulator build in it (OrbStack or Docker is installed on the dev Mac, arm64):
   ```
   docker build -t sonix-dev sonix-player/tools/dev
   docker run --rm -v "$PWD":/src -w /src/sonix-player sonix-dev make host -j8
   ```
   Expected: `sonix_player_host` is built with no errors.
3. Document in the README how to see the simulator window from macOS. Try, in order: XQuartz with `-e DISPLAY=host.docker.internal:0`; otherwise `SDL_VIDEODRIVER=offscreen` for headless smoke runs. Record which one worked.
4. Commit: "Add a Linux dev container for the host build".

## Task 1: Unit test harness

**Files:** create `sonix-player/tests/abs/test.h`, modify `sonix-player/Makefile` (add an `abs-test` target near the `host` target, line 236).

`test.h`:
```c
#ifndef ABS_TEST_H
#define ABS_TEST_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
static int t_fail, t_run;
#define CHECK(c) do { t_run++; if (!(c)) { t_fail++; fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(a, b) CHECK(strcmp((a), (b)) == 0)
#define CHECK_NEAR(a, b) CHECK(fabs((double)(a) - (double)(b)) < 0.001)
#define TEST_MAIN(body) int main(void) { body; printf("%d checks, %d failed\n", t_run, t_fail); return t_fail != 0; }
char *read_fixture(const char *name); /* in tests/abs/fixture.c, reads tests/abs/fixtures/<name> */
#endif
```

Makefile target (uses `cc`, no SDL/ALSA, so it runs on macOS too):
```make
ABS_TEST_SRC = src/system/abs/absmap.c src/system/abs/absparse.c src/system/abs/abssession.c src/system/core/json.c tests/abs/fixture.c
abs-test:
	@mkdir -p build_test
	@for t in tests/abs/test_*.c; do \
		n=$$(basename $$t .c); \
		cc -std=gnu11 -Wall -Werror -g -I. -DABS_TEST=1 $$t $(ABS_TEST_SRC) -lm -o build_test/$$n || exit 1; \
		(cd tests/abs && ../../build_test/$$n) || exit 1; \
	done
.PHONY: abs-test
```
Add `sonix-player/build_test` to the root `.gitignore`. Commit.

## Task 2: Sidecar and position mapping (`absmap`)

**Files:** create `src/system/abs/absmap.h`, `src/system/abs/absmap.c`, `tests/abs/test_absmap.c`, `tests/abs/fixtures/sidecar.json`.

API:
```c
#define ABS_MAX_TRACKS 256
#define ABS_ID_MAX 64
typedef struct {
	int index;
	char ino[32];          /* string: values exceed 2^53 */
	char file[256];        /* file name inside the book folder */
	double start_offset;   /* seconds into the book */
	double duration;
} abs_track_t;
typedef struct {
	char server[256];
	char item_id[ABS_ID_MAX];
	char library_id[ABS_ID_MAX];
	char title[256];
	char author[256];
	double duration;
	int track_count;
	abs_track_t tracks[ABS_MAX_TRACKS];
} abs_book_t;

bool absmap_load(const char *book_dir, abs_book_t *out);           /* reads <book_dir>/.abs.json */
bool absmap_save(const char *book_dir, const abs_book_t *book);    /* tmp + rename */
/* file name (basename) + seconds in that file -> seconds in book; -1 if the file is not a track */
double absmap_to_book(const abs_book_t *b, const char *file, double seconds);
/* seconds in book -> track index into b->tracks and seconds within it; clamps to [0, duration] */
bool absmap_from_book(const abs_book_t *b, double book_seconds, int *track_out, double *seconds_out);
```
`absmap_from_book` picks the track where `start_offset <= t < start_offset + duration`. A `t` at or beyond the end maps to the last track at its duration.

Tests (write first, see them fail, then implement):
- Three tracks (0/100/250 s offsets, durations 100/150/80): `to_book("02 - b.mp3", 10) == 110`, `from_book(260) == (track 2, 10)`, `from_book(0) == (0, 0)`, `from_book(9999) == (2, 80)`, unknown file → -1.
- save → load round-trip keeps every field, and an `ino` of `"649644248522215260"` stays exact.

Run `make abs-test`. Expected: `N checks, 0 failed`. Commit.

## Task 3: Response parsing (`absparse`)

**Files:** create `src/system/abs/absparse.h/.c`, `tests/abs/test_absparse.c`, fixtures `libraries.json`, `items_page.json`, `item_expanded.json`, `progress.json`, `local_all_reply.json`.

Write the fixtures by hand from the shapes in the API table. Once Task 12 has a real server, replace them with captured responses (keys and private data removed).

API:
```c
typedef struct { char id[ABS_ID_MAX]; char name[128]; } abs_library_t;
typedef struct { char id[ABS_ID_MAX]; char title[256]; char author[256]; double duration; } abs_item_summary_t;
typedef struct { double current_time; double duration; bool is_finished; long long last_update_ms; bool found; } abs_progress_t;
typedef struct { char id[64]; bool success; bool progress_synced; } abs_sync_result_t;

int  absparse_libraries(const char *json, abs_library_t *out, int max);        /* only mediaType "book" */
int  absparse_items_page(const char *json, abs_item_summary_t *out, int max, int *total_out);
bool absparse_item(const char *json, const char *server, abs_book_t *out);      /* fills tracks from media.tracks + ino from audioFiles by index */
bool absparse_progress(const char *json, abs_progress_t *out);
int  absparse_local_all_reply(const char *json, abs_sync_result_t *out, int max);
```
`absparse_item` must match each `media.tracks[i].index` to the `media.audioFiles[]` entry with the same `index` to get `ino` and `metadata.filename`. Skip audio files with `index == -1` (excluded on the server). Set `file` to `"%02d - %s"` of index and filename.

Tests: one per function against its fixture, including a podcast library that is filtered out and an excluded audio file. Commit.

## Task 4: Sessions and queue (`abssession`)

**Files:** create `src/system/abs/abssession.h/.c`, `tests/abs/test_abssession.c`.

A session is one continuous listening stretch on one book. It ends on pause, stop, book change, or at midnight local time.

```c
typedef struct {
	char id[40];            /* random UUID v4, made on begin */
	char item_id[ABS_ID_MAX];
	char library_id[ABS_ID_MAX];
	char title[256], author[256];
	double duration;
	double start_time;      /* book seconds when the stretch began */
	double current_time;    /* book seconds now */
	double time_listening;  /* wall seconds actually played */
	long long started_at_ms, updated_at_ms;
} abs_session_t;

void abssession_begin(abs_session_t *s, const abs_book_t *b, double book_seconds, long long now_ms);
void abssession_tick(abs_session_t *s, double book_seconds, double listened_delta, long long now_ms);
/* JSON for one session in local-all format; returns malloc'd string */
char *abssession_to_json(const abs_session_t *s);
/* {"sessions":[...],"deviceInfo":{"clientName":"Sonix Player","deviceId":...}} */
char *abssession_batch_json(const abs_session_t *list, int n, const char *device_id);
/* queue file: one JSON object per line; upsert by id; remove by id */
bool abssession_queue_put(const char *path, const abs_session_t *s);
int  abssession_queue_load(const char *path, abs_session_t *out, int max);
bool abssession_queue_remove(const char *path, const char *const *ids, int n);
```
JSON fields per session: `id, libraryItemId, libraryId, mediaType:"book", displayTitle, displayAuthor, duration, playMethod:3, startTime, currentTime, timeListening, startedAt, updatedAt`. For the UUID, use `/dev/urandom` on device and `rand()` with a seed in tests (`#ifdef ABS_TEST`).

Tests:
- begin → tick ×3 accumulates `time_listening`, `current_time` follows, and `updated_at_ms` is the last tick.
- JSON round-trips through `json_parse`, with field names exactly as listed.
- put same id twice → load returns 1 entry with the newer values. put 3, remove 2 → 1 left. A missing file loads 0.

Commit.

## Task 5: HTTP client (`absapi`)

**Files:** create `src/system/abs/absapi.h/.c`.

Thin wrappers over `http_request()` (`src/system/net/http.h`). Each builds `extra_headers = "Authorization: Bearer <key>\r\n"`, sets `want_error_body`, and returns the HTTP status through an out param. Use `allow_empty_body = true` for the POST. Functions: `absapi_me`, `absapi_libraries`, `absapi_items_page`, `absapi_item`, `absapi_progress`, `absapi_post_sessions`, `absapi_cover_url`, `absapi_file_url`. Strip a trailing `/` from the server URL. Percent-encode path ids with `http_url_encode`. Response limit: 4 MB for item pages, 1 MB otherwise. Timeout: 20 s.

No unit test (network). Verified in Task 12. Add the new `.c` files to the Makefile's source list if it is not a wildcard; check how `src/system/listenbrainz` gets compiled. Build with `make host` in the container: no warnings. Commit.

## Task 6: Settings and API key (`abssettings`, key storage)

**Files:** create `src/gui/settings/abssettings.h/.c`; modify `src/gui/settings/musicsettings.c` (next to line 1921, `listenbrainzsettings_init`); create `src/system/abs/abs.h/.c` (state: server, key, enabled; `abs_init()` called from `src/main.c` next to `listenbrainz_init()` at line 1965).

- The key is saved to `<config dir>/audiobookshelf.key` (0600) using the ListenBrainz `save_session` pattern. The server URL goes in config `[audiobookshelf] server`.
- The settings page, copied in structure from `listenbrainzsettings.c`, has these rows:
  - Enabled switch.
  - Server URL (keyboard entry).
  - API key, which takes three routes:
    1. "Enter key": keyboard entry. Trim whitespace as `listenbrainz_login` does.
    2. "Load from SD card": reads `<sd>/audiobookshelf-key.txt`, then deletes the file once the key is saved.
    3. The Wi-Fi transfer web page: if `src/system/net/wifitransfer.c` / `webcgi.c` can take a form post cheaply, add a field there. Otherwise skip it for v1 and note it.
  - "Test connection": runs `absapi_me` on a worker thread and shows the username, or the error text for 401 (invalid key), connection or TLS failure (`http_last_error()`).
  - Status line: signed in as, queued sessions count.
- Add the language keys to all 24 ini files.

Verify in the simulator: enter a URL and key, test the connection against a real server, restart, and check that the values persist. Commit.

## Task 7: Downloads (`absdl`)

**Files:** create `src/system/abs/absdl.h/.c`; modify `src/system/device/power.c` line 645 (add `absdl_busy() || abssync_network_wanted()` to `wifi_in_use`).

Model it on `src/system/streaming/podcastdl.c` (a `.part` file, then rename; a cancel flag; a state plus done/total bytes for the UI), and extend it:
1. `absdl_start(item_id)`: fetch the item, `absparse_item`, make the folder `<sd>/Audiobooks/Audiobookshelf/<safe author>/<safe title>/` (use `podcastdl_safe_name`), and save the sidecar with a `"complete": false` flag.
2. For each track: if the final file exists with the expected size, skip it. Otherwise open `http_stream` on the file URL. If `.part` exists, send `Range: bytes=<size>-` and append on 206, or restart on 200. `http_stream_open` currently sends no custom headers, so add an `http_stream_open_ex(st, url, extra_headers, timeout)` to `http.c`/`http.h` that accepts any 2xx, including 206. Write in 64 KB chunks and keep a running total for progress. When a file finishes, rename it.
3. Download the cover to `cover.jpg` in the folder (`audiobookdb` / `albumart.c` will pick up folder art; confirm the file name it looks for).
4. Set the sidecar to `complete: true`, then trigger `audiobookdb_scan_start` with the existing scan root (see `gui/library/audiobooks.c:1521`).
5. One download at a time, queued FIFO; downloads survive a reboot by resuming incomplete sidecars at `abs_init`.
6. Free space: before starting, check `statvfs` on the SD card against the item `size`, with a 50 MB margin.

Verify in the simulator against a real server: download a multi-file book, kill the process mid-file, restart, and check that the download resumes (log shows 206) and the book appears under Audiobooks with all parts in order. Commit.

## Task 8: Recording sessions from playback

**Files:** modify `src/system/playback/audiobook.c` (position notes around line 500–512, finish at 488); create `src/system/abs/abssync.h/.c` (session part).

- `abssync_on_position(const char *file_path, double seconds, bool playing)`: called from `audiobook_note_position` / the save path. It finds the book folder, `absmap_load`s it (cache the last one), and returns at once if there is no sidecar.
- Do not record sessions while the system clock is unset (year before 2025, for example, after a battery drain). Check how `src/gui/settings/timeset.c` and the Wi-Fi time sync report this.
- Only start a session once the player has actually played this book for at least 5 s since it was opened. This avoids sending a stale position that would un-finish a finished book.
- Tick the open session with the book position from `absmap_to_book` and the listened time. Do not count time while paused, and divide by playback speed (`audiobook_speed()`) for `time_listening`.
- On pause/stop/book change/midnight: close the session, `abssession_queue_put`, write `<config>/audiobookshelf.progress` (`itemId updatedAtMs`), and wake the sync worker.
- While playing: `abssession_queue_put` every 60 s so a crash loses at most a minute.
- On finish (`audiobookdb_mark_finished` path): tick to `current_time = duration` and close. The server marks it finished through its "time remaining" rule. Verify that in Task 12; if it does not, add a follow-up `PATCH /api/me/progress/:id {isFinished:true}` only for this case.

Test: extend `test_abssession.c` with the 5-second gate and the speed adjustment if the logic sits in pure functions. Keep it there. Commit.

## Task 9: Sync worker (upload and pull)

**Files:** `src/system/abs/abssync.c` (worker part).

Worker thread, woken by condition variable or every 60 s:
1. Do nothing unless enabled, a key exists, and `wifi_get_status().state == WIFI_STATE_CONNECTED`.
2. **Upload:** load the queue, `abssession_sort_for_upload` (newest first), and send in batches of 20 with `absapi_post_sessions`. Remove ids whose result has `success`. Leave failures queued. On network error or 5xx, back off 30 s, doubling to a 15 min cap, reset on Wi-Fi reconnect. On 401, stop and set the status to "key rejected". On another 4xx for one session, keep it but skip it for 6 h, and drop it after 5 tries with a log line.
3. **Pull** (after each successful upload, and on Wi-Fi connect): for each downloaded book (folders with a complete sidecar), `GET /api/me/progress/:id`. If the server `lastUpdate` > the local `audiobookshelf.progress` time for that item, and the book is not the one currently loaded in the player:
   - `isFinished`: `audiobookdb_mark_finished` on the book.
   - Otherwise: `absmap_from_book` → `audiobookdb_save_position(book, file, seconds)`. Then record the server `lastUpdate` locally.
   
   For the book currently loaded, store the server position, and when the user next resumes it, show a one-line prompt "Server is at 4:12:05, jump there?". The GUI can poll `abssync_pending_jump()`.
4. `abssync_network_wanted()` returns true while a request is in flight (as ListenBrainz does) and while the queue is non-empty and Wi-Fi is up.

Verify against a real server (Task 12). Commit.

## Task 10: Browse and download UI (`abspage`)

**Files:** create `src/gui/library/abspage.h/.c`; modify `src/gui/library/audiobooks.c` to add an "Audiobookshelf" entry row (only when enabled and a key is set).

Screens, built with the list components the Audiobooks and Podcast pages use (`gui/library/medialist.c`, `gui/streaming/podcastpage.c` for loading states):
1. Libraries (skipped if there is only one).
2. Books: title, author, duration, and a "downloaded"/"downloading n%" badge from the sidecar or `absdl` state. Load 50 per page as the list scrolls (`page` is 0-based).
3. Book detail: cover, title, author, duration, the server progress (from `absapi_progress`), and a Download / Cancel / Delete download button. "Play" on a downloaded book opens it through the existing audiobook path.

All network calls run off the LVGL thread. Show "Wi-Fi is off" and "Can't reach server" states. Add language keys. Verify in the simulator. Commit.

## Task 11: Delete and housekeeping

**Files:** `abspage.c`, `absdl.c`.

- Delete download: remove the folder and its sidecar, then rescan. The server progress is untouched.
- Signing out (clearing the key) keeps downloads and drops the session queue after a confirm, because those sessions belong to the old account.
- Commit.

## Task 12: End-to-end check against a real server

Needs an Audiobookshelf server (v2.26+) and an API key (Settings → API Keys, admin only). Run in the simulator, then on the R1:

- [ ] Test connection shows the right user; a wrong key shows "key rejected".
- [ ] A multi-file book and a single `.m4b` both download, resume after an interruption (206 in the log), and play with chapters.
- [ ] Listen 2 min offline → reconnect → the server shows the new position and the listening time in stats.
- [ ] Listen on another device → reconnect the R1 → the R1 resume point moves to the server position.
- [ ] Listen offline on the R1 *after* the other device → reconnect → the R1 position wins on the server.
- [x] Finishing a book marks it finished on the server (probe, 2026-12-21).
- [ ] Same, from real playback on the R1.
- [ ] A finished book opened but not played does not become unfinished on the server.
- [ ] Wi-Fi stays up while the queue uploads, and parks afterwards (power.c).
- [ ] Replace the hand-written fixtures with captured responses and rerun `make abs-test`.

Build the R1 firmware (`make target`, then `sonix-packer/sonix_firmware_packer.sh` with your own `r1_original.upt`) only after the simulator passes. Flash `r1.upt` **only** to the R1.

## Out of scope for v1

Streaming without downloading, bookmark sync, podcasts from Audiobookshelf, username/password login, ebook progress.
