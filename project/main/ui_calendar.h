#pragma once
#include "lvgl.h"

void ui_calendar_init(lv_obj_t *screen);
void ui_calendar_update(void);
void ui_calendar_deactivate(void); /* call before scr_clear to prevent render on freed cells */

typedef void (*panchang_open_fn_t)(int day, int month, int year, int dow);
void ui_calendar_set_panchang_cb(panchang_open_fn_t cb);

void app_open_menu(void);
