#include "absmap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/system/abs/absjson.h"
#include "src/system/core/json.h"

// A sidecar for a few hundred tracks is tens of kilobytes; anything far past
// that is not one of ours.
#define SIDECAR_LIMIT (1024 * 1024)

static bool sidecar_path(const char *book_dir, char *out, size_t size) { return snprintf(out, size, "%s/%s", book_dir, ABS_SIDECAR) < (int)size; }

bool absmap_load(const char *book_dir, abs_book_t *out) {
	memset(out, 0, sizeof(*out));
	char path[1024];
	if (!sidecar_path(book_dir, path, sizeof(path))) {
		return false;
	}
	char *text = abs_read_file(path, SIDECAR_LIMIT);
	if (!text) {
		return false;
	}
	json_doc_t doc;
	bool ok = json_parse(text, &doc);
	if (ok) {
		int root = json_root(&doc);
		json_obj_str(&doc, root, "server", out->server, sizeof(out->server));
		json_obj_str(&doc, root, "itemId", out->item_id, sizeof(out->item_id));
		json_obj_str(&doc, root, "libraryId", out->library_id, sizeof(out->library_id));
		json_obj_str(&doc, root, "title", out->title, sizeof(out->title));
		json_obj_str(&doc, root, "author", out->author, sizeof(out->author));
		out->duration = json_double(&doc, json_get(&doc, root, "duration"), 0);
		out->size = json_obj_llong(&doc, root, "size", 0);
		out->complete = json_obj_bool(&doc, root, "complete", false);
		int tracks = json_get(&doc, root, "tracks");
		int n = json_len(&doc, tracks);
		for (int i = 0; i < n && out->track_count < ABS_MAX_TRACKS; i++) {
			int t = json_at(&doc, tracks, i);
			abs_track_t *tr = &out->tracks[out->track_count];
			tr->index = (int)json_obj_long(&doc, t, "index", 0);
			json_obj_str(&doc, t, "ino", tr->ino, sizeof(tr->ino));
			json_obj_str(&doc, t, "file", tr->file, sizeof(tr->file));
			tr->start_offset = json_double(&doc, json_get(&doc, t, "startOffset"), 0);
			tr->duration = json_double(&doc, json_get(&doc, t, "duration"), 0);
			if (tr->file[0]) {
				out->track_count++;
			}
		}
		ok = out->item_id[0] != '\0';
		json_free(&doc);
	}
	free(text);
	return ok;
}

bool absmap_save(const char *book_dir, const abs_book_t *b) {
	char path[1024];
	if (!sidecar_path(book_dir, path, sizeof(path))) {
		return false;
	}
	absbuf_t o;
	absbuf_init(&o);
	absbuf_printf(&o, "{\n  \"server\": ");
	absbuf_json_str(&o, b->server);
	absbuf_printf(&o, ",\n  \"itemId\": ");
	absbuf_json_str(&o, b->item_id);
	absbuf_printf(&o, ",\n  \"libraryId\": ");
	absbuf_json_str(&o, b->library_id);
	absbuf_printf(&o, ",\n  \"title\": ");
	absbuf_json_str(&o, b->title);
	absbuf_printf(&o, ",\n  \"author\": ");
	absbuf_json_str(&o, b->author);
	absbuf_printf(&o, ",\n  \"duration\": ");
	absbuf_json_num(&o, b->duration);
	absbuf_printf(&o, ",\n  \"size\": %lld,\n  \"complete\": %s,\n  \"tracks\": [", b->size, b->complete ? "true" : "false");
	for (int i = 0; i < b->track_count; i++) {
		const abs_track_t *t = &b->tracks[i];
		absbuf_printf(&o, "%s\n    {\"index\": %d, \"ino\": ", i ? "," : "", t->index);
		absbuf_json_str(&o, t->ino);
		absbuf_printf(&o, ", \"file\": ");
		absbuf_json_str(&o, t->file);
		absbuf_printf(&o, ", \"startOffset\": ");
		absbuf_json_num(&o, t->start_offset);
		absbuf_printf(&o, ", \"duration\": ");
		absbuf_json_num(&o, t->duration);
		absbuf_printf(&o, "}");
	}
	absbuf_printf(&o, "\n  ]\n}\n");
	char *text = absbuf_take(&o);
	if (!text) {
		return false;
	}
	bool ok = abs_write_file(path, text);
	free(text);
	return ok;
}

void absmap_safe_name(const char *in, const char *fallback, char *out, size_t size) {
	if (size == 0) {
		return;
	}
	out[0] = '\0';
	const unsigned char *s = (const unsigned char *)(in ? in : "");
	// Leading spaces and dots.
	while (*s == ' ' || *s == '.') {
		s++;
	}
	size_t n = 0;
	while (*s) {
		// One UTF-8 sequence (or one byte) at a time, so a cut never lands
		// inside one.
		size_t len = 1;
		if (*s >= 0xC0) {
			len = *s >= 0xF0 ? 4 : *s >= 0xE0 ? 3 : 2;
			for (size_t k = 1; k < len; k++) {
				if ((s[k] & 0xC0) != 0x80) {
					len = 1; // not valid UTF-8: take the byte alone
					break;
				}
			}
		}
		if (n + len >= size) {
			break;
		}
		if (len == 1) {
			unsigned char c = *s;
			bool bad = c < 0x20 || c == 0x7F || strchr("/\\:*?\"<>|", c) != NULL;
			out[n++] = bad ? '_' : (char)c;
		} else {
			memcpy(out + n, s, len);
			n += len;
		}
		s += len;
	}
	// Trailing spaces and dots: Windows, and some FAT drivers, refuse them.
	while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) {
		n--;
	}
	out[n] = '\0';
	if (!n) {
		snprintf(out, size, "%s", fallback ? fallback : "_");
	}
}

bool absmap_book_dir(const char *root, const abs_book_t *b, char *out, size_t size) {
	// 120 bytes a part keeps a full path well inside FAT's limits.
	char author[121], title[121];
	absmap_safe_name(b->author, "Unknown author", author, sizeof(author));
	absmap_safe_name(b->title, b->item_id, title, sizeof(title));
	return snprintf(out, size, "%s/%s/%s", root, author, title) < (int)size;
}

double absmap_to_book(const abs_book_t *b, const char *file, double seconds) {
	if (!file) {
		return -1;
	}
	const char *slash = strrchr(file, '/');
	const char *name = slash ? slash + 1 : file;
	for (int i = 0; i < b->track_count; i++) {
		if (strcmp(b->tracks[i].file, name) == 0) {
			return b->tracks[i].start_offset + (seconds > 0 ? seconds : 0);
		}
	}
	return -1;
}

bool absmap_from_book(const abs_book_t *b, double t, int *track_out, double *seconds_out) {
	if (b->track_count <= 0) {
		return false;
	}
	if (t <= 0) {
		*track_out = 0;
		*seconds_out = 0;
		return true;
	}
	for (int i = 0; i < b->track_count; i++) {
		const abs_track_t *tr = &b->tracks[i];
		if (t >= tr->start_offset && t < tr->start_offset + tr->duration) {
			*track_out = i;
			*seconds_out = t - tr->start_offset;
			return true;
		}
	}
	// Past the end, or in a gap the table does not cover: the end of the last
	// track that starts at or before t.
	int best = 0;
	for (int i = 0; i < b->track_count; i++) {
		if (b->tracks[i].start_offset <= t) {
			best = i;
		}
	}
	const abs_track_t *tr = &b->tracks[best];
	double in = t - tr->start_offset;
	*track_out = best;
	*seconds_out = in < tr->duration ? in : tr->duration;
	return true;
}
