// The link between a downloaded book on the SD card and its Audiobookshelf
// item, and the mapping between the two ways of saying where you are in it.
//
// Sonix keeps an audiobook position as a file and a time inside that file.
// Audiobookshelf keeps one time for the whole book, with each audio file
// ("track") starting at its own offset. The sidecar, `.abs.json` in the book's
// folder, holds that track table so either side can be turned into the other.
#ifndef ABSMAP_H
#define ABSMAP_H

#include <stdbool.h>
#include <stddef.h>

#define ABS_MAX_TRACKS 256
#define ABS_ID_MAX 64
#define ABS_SIDECAR ".abs.json"

typedef struct {
	int index;
	// The server's inode for the file. A string on purpose: the values run to
	// about 18 digits, past what a double (the JSON number type) holds exactly.
	char ino[32];
	char file[256];		 // file name inside the book folder
	double start_offset; // seconds into the book
	double duration;	 // seconds
} abs_track_t;

typedef struct {
	char server[256];
	char item_id[ABS_ID_MAX];
	char library_id[ABS_ID_MAX];
	char title[256];
	char author[256];
	double duration;
	long long size; // bytes, all audio files together; 0 when unknown
	bool complete;	// every track downloaded
	int track_count;
	abs_track_t tracks[ABS_MAX_TRACKS];
} abs_book_t;

// Reads <book_dir>/.abs.json. False if it is missing or unreadable.
bool absmap_load(const char *book_dir, abs_book_t *out);

// Writes <book_dir>/.abs.json through a temporary file and a rename, so a
// power cut leaves either the old sidecar or the new one.
bool absmap_save(const char *book_dir, const abs_book_t *book);

// File name (a bare name or a path: only the last component counts) plus
// seconds into that file, to seconds into the book. -1 when the file is not
// one of the book's tracks.
double absmap_to_book(const abs_book_t *b, const char *file, double seconds);

// Seconds into the book to a track (an index into b->tracks) and seconds into
// it. Times before the start map to the first track at 0, times at or past the
// end to the last track at its full duration. False when the book has no
// tracks.
bool absmap_from_book(const abs_book_t *b, double book_seconds, int *track_out, double *seconds_out);

// A title or author made safe as one folder name on a FAT32 or exFAT card:
// characters those refuse (/ \ : * ? " < > |) and control characters become
// '_', leading and trailing spaces and dots go, and the result is cut to fit
// `size` without splitting a UTF-8 sequence. `fallback` when nothing is left.
void absmap_safe_name(const char *in, const char *fallback, char *out, size_t size);

// <root>/<author>/<title> for a book, each part made safe. False if it does
// not fit.
bool absmap_book_dir(const char *root, const abs_book_t *b, char *out, size_t size);

#endif /* ABSMAP_H */
