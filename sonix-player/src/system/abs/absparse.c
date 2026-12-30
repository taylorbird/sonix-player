#include "absparse.h"

#include <stdio.h>
#include <string.h>

#include "src/system/core/json.h"

// An id that may arrive as a string or as a bare number. Numbers are copied as
// the server wrote them: through a double, an 18-digit inode would lose its
// last digits and name another file.
static void id_text(const json_doc_t *doc, int tok, char *out, size_t size) {
	out[0] = '\0';
	if (tok < 0) {
		return;
	}
	const json_tok_t *t = &doc->toks[tok];
	if (t->type == JSON_STRING) {
		json_str(doc, tok, out, size);
	} else if (t->type == JSON_NUMBER) {
		int len = t->end - t->start;
		snprintf(out, size, "%.*s", len, doc->text + t->start);
	}
}

static double num(const json_doc_t *doc, int obj, const char *key) { return json_double(doc, json_get(doc, obj, key), 0); }

int absparse_libraries(const char *json, abs_library_t *out, int max) {
	json_doc_t doc;
	if (!json || !json_parse(json, &doc)) {
		return -1;
	}
	int arr = json_get(&doc, json_root(&doc), "libraries");
	int n = -1;
	if (arr >= 0 && doc.toks[arr].type == JSON_ARRAY) {
		n = 0;
		int len = json_len(&doc, arr);
		for (int i = 0; i < len && n < max; i++) {
			int lib = json_at(&doc, arr, i);
			char type[16];
			json_obj_str(&doc, lib, "mediaType", type, sizeof(type));
			if (strcmp(type, "book") != 0) {
				continue;
			}
			json_obj_str(&doc, lib, "id", out[n].id, sizeof(out[n].id));
			json_obj_str(&doc, lib, "name", out[n].name, sizeof(out[n].name));
			if (out[n].id[0]) {
				n++;
			}
		}
	}
	json_free(&doc);
	return n;
}

int absparse_items_page(const char *json, abs_item_summary_t *out, int max, int *total_out) {
	json_doc_t doc;
	if (!json || !json_parse(json, &doc)) {
		return -1;
	}
	int root = json_root(&doc);
	int arr = json_get(&doc, root, "results");
	int n = -1;
	if (arr >= 0 && doc.toks[arr].type == JSON_ARRAY) {
		n = 0;
		if (total_out) {
			*total_out = (int)json_obj_long(&doc, root, "total", 0);
		}
		int len = json_len(&doc, arr);
		for (int i = 0; i < len && n < max; i++) {
			int item = json_at(&doc, arr, i);
			abs_item_summary_t *s = &out[n];
			memset(s, 0, sizeof(*s));
			json_obj_str(&doc, item, "id", s->id, sizeof(s->id));
			int media = json_get(&doc, item, "media");
			int meta = json_get(&doc, media, "metadata");
			json_obj_str(&doc, meta, "title", s->title, sizeof(s->title));
			json_obj_str(&doc, meta, "authorName", s->author, sizeof(s->author));
			s->duration = num(&doc, media, "duration");
			s->size = json_obj_llong(&doc, media, "size", 0);
			if (s->id[0]) {
				n++;
			}
		}
	}
	json_free(&doc);
	return n;
}

bool absparse_item(const char *json, const char *server, abs_book_t *out) {
	memset(out, 0, sizeof(*out));
	json_doc_t doc;
	if (!json || !json_parse(json, &doc)) {
		return false;
	}
	int root = json_root(&doc);
	int media = json_get(&doc, root, "media");
	bool ok = false;
	if (media >= 0 && doc.toks[root].type == JSON_OBJECT) {
		snprintf(out->server, sizeof(out->server), "%s", server ? server : "");
		json_obj_str(&doc, root, "id", out->item_id, sizeof(out->item_id));
		json_obj_str(&doc, root, "libraryId", out->library_id, sizeof(out->library_id));
		int meta = json_get(&doc, media, "metadata");
		json_obj_str(&doc, meta, "title", out->title, sizeof(out->title));
		json_obj_str(&doc, meta, "authorName", out->author, sizeof(out->author));
		out->duration = num(&doc, media, "duration");
		out->size = json_obj_llong(&doc, media, "size", 0);

		int tracks = json_get(&doc, media, "tracks");
		int files = json_get(&doc, media, "audioFiles");
		int nt = json_len(&doc, tracks), nf = json_len(&doc, files);
		for (int i = 0; i < nt && out->track_count < ABS_MAX_TRACKS; i++) {
			int t = json_at(&doc, tracks, i);
			int index = (int)json_obj_long(&doc, t, "index", -1);
			if (index < 0) {
				continue;
			}
			// The track carries the timing, the audio file the inode the
			// download needs; they share `index`.
			int file = -1;
			for (int k = 0; k < nf; k++) {
				int f = json_at(&doc, files, k);
				if (json_obj_long(&doc, f, "index", -2) == index) {
					file = f;
					break;
				}
			}
			if (file < 0) {
				continue;
			}
			abs_track_t *tr = &out->tracks[out->track_count];
			tr->index = index;
			id_text(&doc, json_get(&doc, file, "ino"), tr->ino, sizeof(tr->ino));
			char name[200];
			json_obj_str(&doc, json_get(&doc, file, "metadata"), "filename", name, sizeof(name));
			if (!tr->ino[0] || !name[0] || strchr(name, '/')) {
				continue;
			}
			snprintf(tr->file, sizeof(tr->file), "%s", name); // numbered below
			tr->start_offset = num(&doc, t, "startOffset");
			tr->duration = num(&doc, t, "duration");
			out->track_count++;
		}
		// Number the files with as many digits as the largest index needs (two
		// at least), so that sorting by name keeps them in playing order.
		int width = 2;
		for (int i = 0; i < out->track_count; i++) {
			int digits = 1;
			for (int v = out->tracks[i].index; v >= 10; v /= 10) {
				digits++;
			}
			width = digits > width ? digits : width;
		}
		for (int i = 0; i < out->track_count; i++) {
			char name[200];
			// The name was read into 200 bytes above, so this keeps all of it.
			snprintf(name, sizeof(name), "%.199s", out->tracks[i].file);
			snprintf(out->tracks[i].file, sizeof(out->tracks[i].file), "%0*d - %s", width, out->tracks[i].index, name);
		}
		ok = out->item_id[0] && out->track_count > 0;
	}
	json_free(&doc);
	return ok;
}

bool absparse_progress(const char *json, abs_progress_t *out) {
	memset(out, 0, sizeof(*out));
	json_doc_t doc;
	if (!json || !json_parse(json, &doc)) {
		return false;
	}
	int root = json_root(&doc);
	bool ok = root >= 0 && doc.toks[root].type == JSON_OBJECT && json_get(&doc, root, "currentTime") >= 0;
	if (ok) {
		out->found = true;
		out->current_time = num(&doc, root, "currentTime");
		out->duration = num(&doc, root, "duration");
		out->is_finished = json_obj_bool(&doc, root, "isFinished", false);
		out->last_update_ms = json_obj_llong(&doc, root, "lastUpdate", 0);
	}
	json_free(&doc);
	return ok;
}

int absparse_local_all_reply(const char *json, abs_sync_result_t *out, int max) {
	json_doc_t doc;
	if (!json || !json_parse(json, &doc)) {
		return -1;
	}
	int arr = json_get(&doc, json_root(&doc), "results");
	int n = -1;
	if (arr >= 0 && doc.toks[arr].type == JSON_ARRAY) {
		n = 0;
		int len = json_len(&doc, arr);
		for (int i = 0; i < len && n < max; i++) {
			int r = json_at(&doc, arr, i);
			abs_sync_result_t *s = &out[n];
			memset(s, 0, sizeof(*s));
			json_obj_str(&doc, r, "id", s->id, sizeof(s->id));
			s->success = json_obj_bool(&doc, r, "success", false);
			s->progress_synced = json_obj_bool(&doc, r, "progressSynced", false);
			s->status = (int)json_obj_long(&doc, r, "statusCode", 0);
			if (s->id[0]) {
				n++;
			}
		}
	}
	json_free(&doc);
	return n;
}
