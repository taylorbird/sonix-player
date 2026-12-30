// Audiobookshelf: the account (server, API key, on/off) and its background
// worker. The settings page talks to this; the downloader and the sync read the
// connection from it.
//
// The key is kept in its own file next to the config (audiobookshelf.key, mode
// 0600), not in the config itself, which the Wi-Fi transfer page can serve.
#ifndef ABS_H
#define ABS_H

#include <stdbool.h>

#include "src/system/abs/absapi.h"

// Read once at startup, from the SD card root, then deleted: typing a key of a
// few hundred characters on the touch screen is the alternative.
#define ABS_KEY_FILE_ON_SD "audiobookshelf-key.txt"

typedef enum {
	ABS_STATE_UNAVAILABLE, // abs_init has not run
	ABS_STATE_OFF,
	ABS_STATE_NOT_SET_UP, // no server or no key
	ABS_STATE_CHECKING,
	ABS_STATE_CONNECTED,
	ABS_STATE_KEY_REJECTED,
	ABS_STATE_UNREACHABLE, // no Wi-Fi, no answer, or the server refused
} abs_state_t;

typedef struct {
	abs_state_t state;
	bool enabled;
	bool has_key;
	char server[256];
	char user[128];	  // from the last successful check
	char detail[256]; // why the last check failed
	unsigned checks;  // goes up by one each time a check finishes
	bool insecure;	  // the server is http://: the key travels in clear
} abs_status_t;

void abs_init(void);

void abs_get_status(abs_status_t *out);

void abs_set_enabled(bool on);

// Saves the server URL (trimmed, trailing slash dropped). False when it is not
// an http:// or https:// URL.
bool abs_set_server(const char *url);

// Saves the API key. False when it is empty or too long.
bool abs_set_key(const char *key);

// Forgets the key (the server URL stays).
void abs_clear_key(void);

// Reads ABS_KEY_FILE_ON_SD from the SD card root, saves it as the key and
// deletes the file. False when there is no such file or it holds no key.
bool abs_load_key_from_sd(void);

// Asks the worker to check the connection (GET /api/me). The result shows in
// abs_get_status: `checks` goes up when it is done.
void abs_check(void);

// A copy of the connection for a worker thread. False when Audiobookshelf is
// off or not set up.
bool abs_conn(absapi_conn_t *out);

// A random id made once and kept in the config, sent with uploaded sessions so
// the server can tell this player from others.
const char *abs_device_id(void);

// The directory the config file lives in, for the module's other files.
const char *abs_config_dir(void);

// Wakes the worker now rather than at its next 30 s round: a session has just
// closed and can be uploaded.
void abs_wake(void);

// True when Wi-Fi is connected with an address (always, in the simulator).
bool abs_online(void);

// True while a request is in flight; keeps Wi-Fi up (power.c).
bool abs_network_wanted(void);

#endif /* ABS_H */
