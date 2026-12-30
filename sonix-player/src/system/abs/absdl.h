// Downloads Audiobookshelf books to the SD card, one at a time.
//
// A book goes to <sd>/Audiobooks/Audiobookshelf/<author>/<title>/, its files
// named "<NN> - <server name>", with the sidecar (.abs.json) beside them. The
// sidecar is written first, marked incomplete, and marked complete last; the
// audiobook scan then picks the folder up like any other book. Each file is
// fetched to a hidden .part file and renamed when whole, and a .part left by
// an interrupted download is resumed with a Range request. Incomplete books
// are queued again at startup.
#ifndef ABSDL_H
#define ABSDL_H

#include <stdbool.h>
#include <stddef.h>

#include "src/system/abs/absmap.h"

#define ABSDL_FOLDER "Audiobookshelf" // inside AUDIOBOOKDB_FOLDER

typedef enum {
	ABSDL_IDLE = 0,
	ABSDL_RUNNING,
	ABSDL_DONE,	  // the last book finished
	ABSDL_FAILED, // the last book stopped; `error` says why
} absdl_state_t;

typedef struct {
	absdl_state_t state;
	char item_id[ABS_ID_MAX]; // the book being (or last) downloaded
	char title[256];
	long long done, total; // bytes, for the book
	int queued;			   // books waiting after this one
	char error[160];
} absdl_status_t;

// Starts the worker and queues any incomplete download found on the card.
void absdl_init(void);

// Queues a book. False when it is already queued or downloading, or the
// queue is full.
bool absdl_start(const char *item_id);

// Stops the book if it is downloading, or drops it from the queue. The files
// already fetched stay, so starting it again resumes.
void absdl_cancel(const char *item_id);

void absdl_get_status(absdl_status_t *out);

// True while a download is running (keeps Wi-Fi up).
bool absdl_busy(void);

// Where downloaded books live: <sd>/Audiobooks/Audiobookshelf. "" without a
// card.
const char *absdl_root(void);

// Looks for a downloaded (or partly downloaded) book. Fills `dir` and
// `complete` when found.
bool absdl_find(const char *item_id, char *dir, size_t size, bool *complete);

// Every book on the card, in one pass: ids into `ids`, whether each is
// complete into `complete`. Returns how many were written.
int absdl_list(char (*ids)[ABS_ID_MAX], bool *complete, int max);

// True while `item_id` is downloading or queued.
bool absdl_pending(const char *item_id);

// Deletes a downloaded book's folder (not while it is downloading).
bool absdl_delete(const char *item_id);

#endif /* ABSDL_H */
