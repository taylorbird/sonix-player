#ifndef ABSSETTINGS_H
#define ABSSETTINGS_H

#include "lvgl/lvgl.h"

#include "src/gui/shell/topbar.h"
#include "src/system/core/config.h"

// Audiobookshelf: server, API key, on/off and a connection check.
void abssettings_init(gui_config_t *cfg);

lv_obj_t *abssettings_screen(void);

#endif /* ABSSETTINGS_H */
