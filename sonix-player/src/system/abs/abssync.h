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

#endif /* ABSSYNC_H */
