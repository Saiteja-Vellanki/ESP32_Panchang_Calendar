#pragma once
#include "lvgl.h"
#include <stdbool.h>

void lockscreen_init(lv_obj_t *cal_scr);
void lockscreen_tick(void);
bool lockscreen_active(void);
void lockscreen_touch_activity(void);
lv_obj_t *lockscreen_get_scr(void);  /* returns the lock screen object */
