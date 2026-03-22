#pragma once
#include "lvgl.h"

#define NOTIF_BAR_H  24   // collapsed status bar height

void notif_bar_add_event(int month, int day, const char *label);
void notif_bar_init(lv_obj_t *screen);
void notif_bar_update(void);
