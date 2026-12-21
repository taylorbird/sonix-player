#include "absapi.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/system/core/json.h"
#include "src/system/net/http.h"

#define TIMEOUT_SECS 20
#define LIMIT_SMALL (1024 * 1024)
#define LIMIT_LARGE (4 * 1024 * 1024)

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int in_flight;
static __thread char last_error[256];

const char *absapi_last_error(void) { return last_error; }

bool absapi_busy(void) {
	pthread_mutex_lock(&lock);
	bool busy = in_flight > 0;
	pthread_mutex_unlock(&lock);
	return busy;
}

static void trim_copy(char *out, size_t size, const char *in) {
	out[0] = '\0';
	if (!in) {
		return;
	}
	while (isspace((unsigned char)*in)) {
		in++;
	}
	size_t len = strlen(in);
	while (len && isspace((unsigned char)in[len - 1])) {
		len--;
	}
	if (len < size) {
		memcpy(out, in, len);
		out[len] = '\0';
	}
}

bool absapi_conn_init(absapi_conn_t *c, const char *server, const char *key) {
	memset(c, 0, sizeof(*c));
	trim_copy(c->server, sizeof(c->server), server);
	trim_copy(c->key, sizeof(c->key), key);
	size_t len = strlen(c->server);
	while (len && c->server[len - 1] == '/') {
		c->server[--len] = '\0';
	}
	return c->server[0] && c->key[0] && (strncmp(c->server, "https://", 8) == 0 || strncmp(c->server, "http://", 7) == 0);
}

void absapi_auth_header(const absapi_conn_t *c, char *out, size_t size) { snprintf(out, size, "Authorization: Bearer %s\r\n", c->key); }

// One request. `*body_out` is set on ABSAPI_OK (caller frees) and NULL
// otherwise.
static absapi_result_t call(const absapi_conn_t *c, const char *method, const char *path, const char *payload, size_t limit, char **body_out) {
	*body_out = NULL;
	last_error[0] = '\0';
	char url[1024], auth[1100];
	if (snprintf(url, sizeof(url), "%s%s", c->server, path) >= (int)sizeof(url)) {
		snprintf(last_error, sizeof(last_error), "URL too long");
		return ABSAPI_REFUSED;
	}
	absapi_auth_header(c, auth, sizeof(auth));
	http_req_t req = {
		.method = method,
		.extra_headers = auth,
		.body = payload,
		.body_len = payload ? strlen(payload) : 0,
		.content_type = payload ? "application/json" : NULL,
		.want_error_body = true,
		.allow_empty_body = true,
	};

	pthread_mutex_lock(&lock);
	in_flight++;
	pthread_mutex_unlock(&lock);

	char *body = NULL;
	size_t len = 0;
	int status = 0;
	http_request(url, &req, &body, &len, limit, TIMEOUT_SECS, &status);

	pthread_mutex_lock(&lock);
	in_flight--;
	pthread_mutex_unlock(&lock);

	if (!body) {
		const char *err = http_last_error();
		snprintf(last_error, sizeof(last_error), "%s", err && err[0] ? err : "no reply from the server");
		return ABSAPI_RETRY;
	}
	if (status >= 200 && status < 300) {
		*body_out = body;
		return ABSAPI_OK;
	}
	// The server answers errors as plain text ("Unauthorized", "Not found").
	snprintf(last_error, sizeof(last_error), "%d %.200s", status, body);
	free(body);
	fprintf(stderr, "absapi: %s %s: %s\n", method ? method : "GET", path, last_error);
	if (status == 401 || status == 403) {
		return ABSAPI_AUTH;
	}
	if (status == 404) {
		return ABSAPI_NOT_FOUND;
	}
	return status >= 500 ? ABSAPI_RETRY : ABSAPI_REFUSED;
}

static absapi_result_t bad_reply(void) {
	snprintf(last_error, sizeof(last_error), "unexpected reply from the server");
	return ABSAPI_REFUSED;
}

absapi_result_t absapi_me(const absapi_conn_t *c, char *username, size_t size) {
	char *body;
	absapi_result_t r = call(c, "GET", "/api/me", NULL, LIMIT_LARGE, &body);
	if (r != ABSAPI_OK) {
		return r;
	}
	json_doc_t doc;
	bool ok = json_parse(body, &doc);
	if (ok) {
		char name[128] = "";
		ok = json_obj_str(&doc, json_root(&doc), "username", name, sizeof(name));
		if (username) {
			snprintf(username, size, "%s", name);
		}
		json_free(&doc);
	}
	free(body);
	return ok ? ABSAPI_OK : bad_reply();
}

absapi_result_t absapi_libraries(const absapi_conn_t *c, abs_library_t *out, int max, int *count) {
	char *body;
	absapi_result_t r = call(c, "GET", "/api/libraries", NULL, LIMIT_SMALL, &body);
	if (r != ABSAPI_OK) {
		return r;
	}
	int n = absparse_libraries(body, out, max);
	free(body);
	if (n < 0) {
		return bad_reply();
	}
	*count = n;
	return ABSAPI_OK;
}

absapi_result_t absapi_items_page(const absapi_conn_t *c, const char *library_id, int page, int per_page, abs_item_summary_t *out, int *count, int *total) {
	char id[3 * ABS_ID_MAX], path[512];
	http_url_encode(library_id, id, sizeof(id));
	snprintf(path, sizeof(path), "/api/libraries/%s/items?limit=%d&page=%d&sort=media.metadata.title&minified=1", id, per_page, page);
	char *body;
	absapi_result_t r = call(c, "GET", path, NULL, LIMIT_LARGE, &body);
	if (r != ABSAPI_OK) {
		return r;
	}
	int n = absparse_items_page(body, out, per_page, total);
	free(body);
	if (n < 0) {
		return bad_reply();
	}
	*count = n;
	return ABSAPI_OK;
}

absapi_result_t absapi_item(const absapi_conn_t *c, const char *item_id, abs_book_t *out) {
	char id[3 * ABS_ID_MAX], path[256];
	http_url_encode(item_id, id, sizeof(id));
	snprintf(path, sizeof(path), "/api/items/%s?expanded=1", id);
	char *body;
	absapi_result_t r = call(c, "GET", path, NULL, LIMIT_LARGE, &body);
	if (r != ABSAPI_OK) {
		return r;
	}
	bool ok = absparse_item(body, c->server, out);
	free(body);
	return ok ? ABSAPI_OK : bad_reply();
}

absapi_result_t absapi_progress(const absapi_conn_t *c, const char *item_id, abs_progress_t *out) {
	memset(out, 0, sizeof(*out));
	char id[3 * ABS_ID_MAX], path[256];
	http_url_encode(item_id, id, sizeof(id));
	snprintf(path, sizeof(path), "/api/me/progress/%s", id);
	char *body;
	absapi_result_t r = call(c, "GET", path, NULL, LIMIT_SMALL, &body);
	if (r != ABSAPI_OK) {
		return r;
	}
	bool ok = absparse_progress(body, out);
	free(body);
	return ok ? ABSAPI_OK : bad_reply();
}

absapi_result_t absapi_post_sessions(const absapi_conn_t *c, const abs_session_t *list, int n, const char *device_id, abs_sync_result_t *results, int *result_count) {
	*result_count = 0;
	char *payload = abssession_batch_json(list, n, device_id);
	if (!payload) {
		snprintf(last_error, sizeof(last_error), "out of memory");
		return ABSAPI_RETRY;
	}
	char *body;
	absapi_result_t r = call(c, "POST", "/api/session/local-all", payload, LIMIT_SMALL, &body);
	free(payload);
	if (r != ABSAPI_OK) {
		return r;
	}
	int got = absparse_local_all_reply(body, results, n);
	free(body);
	if (got < 0) {
		return bad_reply();
	}
	*result_count = got;
	return ABSAPI_OK;
}

void absapi_file_url(const absapi_conn_t *c, const char *item_id, const char *ino, char *out, size_t size) {
	char id[3 * ABS_ID_MAX], in[96];
	http_url_encode(item_id, id, sizeof(id));
	http_url_encode(ino, in, sizeof(in));
	snprintf(out, size, "%s/api/items/%s/file/%s/download", c->server, id, in);
}

void absapi_cover_url(const absapi_conn_t *c, const char *item_id, int width, char *out, size_t size) {
	char id[3 * ABS_ID_MAX];
	http_url_encode(item_id, id, sizeof(id));
	snprintf(out, size, "%s/api/items/%s/cover?width=%d&format=jpeg", c->server, id, width);
}
