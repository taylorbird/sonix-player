#ifndef ABSPAGE_H
#define ABSPAGE_H

#include "src/gui/shell/topbar.h"

// Browsing an Audiobookshelf server: its libraries, their books, and a page
// per book to download it, cancel or delete the download.
void abspage_init(gui_config_t *cfg);

// Opens the server's books (or its libraries, when there is more than one),
// or the Audiobookshelf settings when it is not set up.
void abspage_open(void);

#endif /* ABSPAGE_H */
