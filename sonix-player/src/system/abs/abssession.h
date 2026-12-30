// Listening sessions for Audiobookshelf.
//
// A session is one continuous stretch of listening to one book: it starts when
// playback starts and ends on pause, stop, a change of book or midnight. Each
// one is kept on disk until the server has taken it. The server records the
// listening time from every session, and moves the book's position to the
// session's only when the session is newer than the progress it already holds.
// That is what makes the newest position win, whichever device it came from.
#ifndef ABSSESSION_H
#define ABSSESSION_H

#include <stdbool.h>

#include "src/system/abs/absmap.h"

typedef struct {
	char id[40]; // random UUID, made by abssession_begin
	char item_id[ABS_ID_MAX];
	char library_id[ABS_ID_MAX];
	char title[256];
	char author[256];
	double duration;	   // of the book, seconds
	double start_time;	   // book seconds when the stretch began
	double current_time;   // book seconds now
	double time_listening; // seconds of real time spent listening
	long long started_at_ms;
	long long updated_at_ms;

	// Upload bookkeeping, kept in the queue file but never sent.
	int failures;
	long long retry_after_ms;
} abs_session_t;

void abssession_begin(abs_session_t *s, const abs_book_t *b, double book_seconds, long long now_ms);

// Moves the session to `book_seconds`, adding `listened` seconds of listening.
void abssession_tick(abs_session_t *s, double book_seconds, double listened, long long now_ms);

// Orders sessions newest first (by updated_at_ms), the order to upload them in.
//
// When a book has no progress on the server yet, the first session uploaded
// creates it, and the server stamps it with its own clock, not the session's
// updatedAt. Every session sent after that in the same batch then looks older
// than the progress and is ignored. Newest first makes the one that creates
// the progress the one whose position should win; when progress already
// exists the order makes no difference.
void abssession_sort_for_upload(abs_session_t *list, int n);

// ---------------------------------------------------------------------------
// The tracker: turns the player's ticks into sessions.
//
// No session starts until the book has really played for ABS_ENGAGE_MS: a
// book merely opened, or a finished one looked at, must not send its saved
// position, which on the server would clear a finished mark or move a newer
// position back. While playing, listening time is the real time between
// ticks, a gap longer than ABS_TICK_GAP_MS (a suspend) counting as none. The
// session is checkpointed every ABS_SAVE_EVERY_MS and closed when playback
// pauses or stops.
// ---------------------------------------------------------------------------

#define ABS_ENGAGE_MS 5000
#define ABS_TICK_GAP_MS 5000
#define ABS_SAVE_EVERY_MS 60000

typedef struct {
	abs_session_t s;
	bool open;
	long long played_ms; // before the session opens: playing time so far
	bool playing;		 // the last tick was a playing one
	long long last_ms;	 // time of the last playing tick
	long long last_save_ms;
} abs_tracker_t;

typedef enum {
	ABS_TRACK_NONE,
	ABS_TRACK_SAVE,	 // the session changed: put t->s in the queue
	ABS_TRACK_CLOSE, // the session ended: put t->s in the queue, it is final
} abs_track_action_t;

// One tick of the player. `book_seconds` is the position in the whole book.
abs_track_action_t abstracker_tick(abs_tracker_t *t, const abs_book_t *b, double book_seconds, bool playing, long long now_ms);

// Ends the session now (the book changed, or the player is closing).
// ABS_TRACK_CLOSE when there was one.
abs_track_action_t abstracker_close(abs_tracker_t *t, long long now_ms);

// How far apart (seconds) the server's place and the player's must be before
// the player asks whether to jump.
#define ABS_OFFER_MIN_GAP 30.0

// Whether to offer the server's place when a book starts playing: the server's
// progress was saved after the last change made on this player
// (`server_ms` > `local_ms`), it is not a finished mark, and it is at least
// ABS_OFFER_MIN_GAP from where the player stands.
bool abs_offer_jump(long long server_ms, long long local_ms, bool server_finished, double server_pos, double local_pos);

// One session as the server's local session object. malloc'd; NULL on failure.
char *abssession_to_json(const abs_session_t *s);

// The body of POST /api/session/local-all. malloc'd; NULL on failure.
char *abssession_batch_json(const abs_session_t *list, int n, const char *device_id);

// The queue: a text file, one session per line. A session already there (same
// id) is replaced, so the session being played can be saved again and again.
bool abssession_queue_put(const char *path, const abs_session_t *s);

// Reads up to `max` sessions. 0 when the file is missing.
int abssession_queue_load(const char *path, abs_session_t *out, int max);

// Removes the sessions with these ids. A missing file is not an error.
bool abssession_queue_remove(const char *path, const char *const *ids, int n);

#endif /* ABSSESSION_H */
