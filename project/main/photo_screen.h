#pragma once
#include "lvgl.h"

/* Show the photo on screen in a circular clip for 30 seconds,
   then call on_done(). Pass the active screen object. */
void photo_screen_show(lv_obj_t *scr, void (*on_done)(void));

/* Called from run_ui_loop every second to advance the countdown */
void photo_screen_tick(void);

/* Returns true while photo is still showing */
bool photo_screen_active(void);
