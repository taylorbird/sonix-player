// Keeps Audiobookshelf in step with what is heard on the player.
//
// Up: the player's ticks become listening sessions (abs_tracker_t), kept in a
// queue file next to the config until the server has taken them, then sent
// newest first. The server applies a session's position only when it is newer
// than the progress it holds, so the newest position wins whichever device it
// came from.
//
// Down: for every downloaded book, the server's progress is read now and
// then; when it is newer than the last change made here, it becomes the
// book's saved position (or finished mark) on the player. The book being
// played is left alone.
#ifndef ABSSYNC_H
#define ABSSYNC_H

#include <stdbool.h>

// Called on every player tick while an audiobook is loaded (GUI thread).
// `file` is the file playing, `seconds` the position in it, `total` its length.
// Does nothing for a book that did not come from Audiobookshelf.
void abssync_note(const char *file, double seconds, double total, bool playing);

// Runs on the Audiobookshelf worker while it is set up and online: uploads
// what is queued and, now and then, reads the server's progress.
void abssync_work(void);

// Sessions waiting to be uploaded.
int abssync_queued(void);

// ---------------------------------------------------------------------------
// "Server is ahead" -- when a book starts playing (first play, or play after
// a pause of over a minute) the server's place for it is read. While that is
// on its way, and while the answer is on screen, no session is recorded:
// nothing is sent until the listener has chosen. The offer is made when the
// server's place is newer than this player's last change and far from where
// the player stands (abs_offer_jump).
// ---------------------------------------------------------------------------

typedef struct {
	unsigned serial; // new offer, new serial
	char item_id[64];
	char title[256];
	char dir[1024];		 // the book's folder
	double server_pos;	 // seconds into the book
	long long server_ms; // when the server's place was saved
} abssync_offer_t;

// True when an offer waits for an answer (GUI thread).
bool abssync_offer(abssync_offer_t *out);

// The answer (GUI thread). `jumped`: the caller moved playback to the
// server's place. Either way the server's place counts as seen, and sessions
// are recorded again.
void abssync_answer(bool jumped);

#endif /* ABSSYNC_H */
