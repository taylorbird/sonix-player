#include "abs.h"

#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "src/system/abs/absjson.h"
#include "src/system/abs/abssync.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/device/system.h"
#include "src/system/net/wifi.h"

#define SECTION "audiobookshelf"
#define KEY_LIMIT 4096

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake;
static bool started;

// All of these under `lock`.
static bool enabled;
static char server[256];
static char key[1024];
static char user[128];
static char detail[256];
static bool checking, check_requested;
static bool last_ok, last_rejected;
static unsigned checks;

static char config_dir[400] = "/tmp";
static char key_path[512];
static char device_id[40];

const char *abs_config_dir(void) { return config_dir; }
const char *abs_device_id(void) { return device_id; }

static void build_paths(void) {
	const char *cfg = config_path();
	if (cfg && cfg[0]) {
		const char *slash = strrchr(cfg, '/');
		if (slash == cfg) {
			snprintf(config_dir, sizeof(config_dir), "/");
		} else if (slash) {
			snprintf(config_dir, sizeof(config_dir), "%.*s", (int)(slash - cfg), cfg);
		} else {
			snprintf(config_dir, sizeof(config_dir), ".");
		}
	}
	snprintf(key_path, sizeof(key_path), "%s/audiobookshelf.key", config_dir);
}

// Copies `in` without surrounding whitespace. False when nothing is left or it
// does not fit.
static bool trimmed(const char *in, char *out, size_t size) {
	out[0] = '\0';
	if (!in) {
		return false;
	}
	while (isspace((unsigned char)*in)) {
		in++;
	}
	size_t len = strlen(in);
	while (len && isspace((unsigned char)in[len - 1])) {
		len--;
	}
	if (!len || len >= size) {
		return false;
	}
	memcpy(out, in, len);
	out[len] = '\0';
	return true;
}

static void load_key_locked(void) {
	key[0] = '\0';
	char *text = abs_read_file(key_path, KEY_LIMIT);
	if (text) {
		trimmed(text, key, sizeof(key));
		free(text);
	}
}

static bool save_key(const char *k) {
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.tmp", key_path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) {
		return false;
	}
	size_t len = strlen(k);
	bool ok = write(fd, k, len) == (ssize_t)len;
	ok = close(fd) == 0 && ok;
	if (!ok || rename(tmp, key_path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

static void make_device_id(void) {
	const char *id = config_get(SECTION, "device_id", "");
	if (id && strlen(id) >= 8 && strlen(id) < sizeof(device_id)) {
		snprintf(device_id, sizeof(device_id), "%s", id);
		return;
	}
	unsigned char r[8] = {0};
	FILE *f = fopen("/dev/urandom", "rb");
	if (f) {
		if (fread(r, 1, sizeof(r), f) != sizeof(r)) {
			memset(r, 0, sizeof(r));
		}
		fclose(f);
	}
	snprintf(device_id, sizeof(device_id), "sonix-%02x%02x%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
	config_set(SECTION, "device_id", device_id);
	config_save();
}

bool abs_online(void) {
#ifdef HOST_BUILD
	// The simulator has no Wi-Fi of its own, but its host has a network.
	return true;
#else
	wifi_status_t w;
	wifi_get_status(&w);
	return w.state == WIFI_STATE_CONNECTED && w.ip[0];
#endif
}

static void run_check(void) {
	absapi_conn_t c;
	pthread_mutex_lock(&lock);
	bool ready = absapi_conn_init(&c, server, key);
	pthread_mutex_unlock(&lock);

	char name[128] = "", why[256] = "";
	absapi_result_t r = ABSAPI_REFUSED;
	if (!ready) {
		snprintf(why, sizeof(why), "%s", tr("abs_not_set_up"));
	} else if (!abs_online()) {
		snprintf(why, sizeof(why), "%s", tr("enable_wi_fi_first"));
		r = ABSAPI_RETRY;
	} else {
		r = absapi_me(&c, name, sizeof(name));
		if (r == ABSAPI_AUTH) {
			snprintf(why, sizeof(why), "%s", tr("abs_key_rejected"));
		} else if (r != ABSAPI_OK) {
			const char *e = absapi_last_error();
			snprintf(why, sizeof(why), "%s", e && e[0] ? e : tr("abs_unreachable"));
		}
	}

	pthread_mutex_lock(&lock);
	checking = false;
	last_ok = r == ABSAPI_OK;
	last_rejected = r == ABSAPI_AUTH;
	if (last_ok) {
		snprintf(user, sizeof(user), "%s", name);
		detail[0] = '\0';
	} else {
		snprintf(detail, sizeof(detail), "%s", why);
	}
	checks++;
	pthread_mutex_unlock(&lock);
	if (r == ABSAPI_OK) {
		printf("abs: check ok, user %s\n", name);
	} else {
		printf("abs: check failed: %s\n", why);
	}
}

// How often the worker looks at Wi-Fi on its own. At boot the check runs
// before Wi-Fi has joined a network; this is what retries it once it has.
#define IDLE_SECS 30

static void *worker_main(void *arg) {
	(void)arg;
	for (;;) {
		pthread_mutex_lock(&lock);
		if (!check_requested) {
			struct timespec until;
			clock_gettime(CLOCK_MONOTONIC, &until);
			until.tv_sec += IDLE_SECS;
			pthread_cond_timedwait(&wake, &lock, &until);
		}
		// Retry a check that failed for want of a connection, once there is
		// one. A rejected key waits for the user.
		bool retry = !check_requested && enabled && server[0] && key[0] && !last_ok && !last_rejected;
		bool run = check_requested || (retry && abs_online());
		check_requested = false;
		checking = run;
		pthread_mutex_unlock(&lock);
		if (run) {
			run_check();
		}

		// Uploads and pulls, once the server has answered and while there is
		// a network. abssync paces itself; this only offers it the chance.
		pthread_mutex_lock(&lock);
		bool can_sync = enabled && server[0] && key[0] && last_ok;
		pthread_mutex_unlock(&lock);
		if (can_sync && abs_online()) {
			abssync_work();
		}
	}
	return NULL;
}

void abs_wake(void) {
	pthread_mutex_lock(&lock);
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
}

void abs_init(void) {
	if (started) {
		return;
	}
	build_paths();
	pthread_condattr_t attr;
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(&wake, &attr);
	pthread_condattr_destroy(&attr);
	pthread_mutex_lock(&lock);
	enabled = config_get_bool(SECTION, "enabled", false);
	snprintf(server, sizeof(server), "%s", config_get(SECTION, "server", ""));
	load_key_locked();
	pthread_mutex_unlock(&lock);
	make_device_id();

	pthread_t thread;
	if (pthread_create(&thread, NULL, worker_main, NULL) != 0) {
		fprintf(stderr, "abs: cannot start the worker\n");
		return;
	}
	pthread_detach(thread);
	started = true;
	if (abs_load_key_from_sd()) {
		printf("abs: key loaded from the SD card\n");
	}
	printf("abs: %s, server %s, %s\n", enabled ? "on" : "off", server[0] ? server : "(none)", key[0] ? "key set" : "no key");
	if (enabled && server[0] && key[0]) {
		abs_check();
	}
}

void abs_get_status(abs_status_t *out) {
	memset(out, 0, sizeof(*out));
	pthread_mutex_lock(&lock);
	out->enabled = enabled;
	out->has_key = key[0] != '\0';
	snprintf(out->server, sizeof(out->server), "%s", server);
	snprintf(out->user, sizeof(out->user), "%s", last_ok ? user : "");
	snprintf(out->detail, sizeof(out->detail), "%s", detail);
	out->checks = checks;
	out->insecure = strncmp(server, "http://", 7) == 0;
	if (!started) {
		out->state = ABS_STATE_UNAVAILABLE;
	} else if (!enabled) {
		out->state = ABS_STATE_OFF;
	} else if (!server[0] || !key[0]) {
		out->state = ABS_STATE_NOT_SET_UP;
	} else if (checking || check_requested) {
		out->state = ABS_STATE_CHECKING;
	} else if (last_ok) {
		out->state = ABS_STATE_CONNECTED;
	} else if (last_rejected) {
		out->state = ABS_STATE_KEY_REJECTED;
	} else {
		out->state = ABS_STATE_UNREACHABLE;
	}
	pthread_mutex_unlock(&lock);
}

void abs_set_enabled(bool on) {
	config_set_bool(SECTION, "enabled", on);
	config_save();
	pthread_mutex_lock(&lock);
	enabled = on;
	pthread_mutex_unlock(&lock);
	if (on) {
		abs_check();
	}
}

bool abs_set_server(const char *url) {
	char clean[256];
	if (!trimmed(url, clean, sizeof(clean))) {
		return false;
	}
	size_t len = strlen(clean);
	while (len && clean[len - 1] == '/') {
		clean[--len] = '\0';
	}
	if (strncmp(clean, "http://", 7) != 0 && strncmp(clean, "https://", 8) != 0) {
		return false;
	}
	config_set(SECTION, "server", clean);
	config_save();
	pthread_mutex_lock(&lock);
	snprintf(server, sizeof(server), "%s", clean);
	last_ok = false;
	pthread_mutex_unlock(&lock);
	return true;
}

bool abs_set_key(const char *k) {
	char clean[1024];
	if (!trimmed(k, clean, sizeof(clean)) || !save_key(clean)) {
		return false;
	}
	pthread_mutex_lock(&lock);
	snprintf(key, sizeof(key), "%s", clean);
	last_ok = false;
	pthread_mutex_unlock(&lock);
	return true;
}

void abs_clear_key(void) {
	unlink(key_path);
	pthread_mutex_lock(&lock);
	key[0] = '\0';
	user[0] = '\0';
	last_ok = false;
	pthread_mutex_unlock(&lock);
}

bool abs_load_key_from_sd(void) {
	const char *sd = storage_sd_root();
	if (!sd || !sd[0]) {
		return false;
	}
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", sd, ABS_KEY_FILE_ON_SD);
	char *text = abs_read_file(path, KEY_LIMIT);
	if (!text) {
		return false;
	}
	bool ok = abs_set_key(text);
	free(text);
	if (ok) {
		unlink(path);
	}
	return ok;
}

void abs_check(void) {
	if (!started) {
		return;
	}
	pthread_mutex_lock(&lock);
	check_requested = true;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
}

bool abs_conn(absapi_conn_t *out) {
	pthread_mutex_lock(&lock);
	bool ok = enabled && absapi_conn_init(out, server, key);
	pthread_mutex_unlock(&lock);
	return ok;
}

bool abs_network_wanted(void) { return absapi_busy(); }
