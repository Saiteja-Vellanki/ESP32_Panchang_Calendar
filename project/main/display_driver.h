#pragma once
#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

/* Initialise panel, LVGL buffers, touch — no LVGL task yet */
void display_init(void);

/* Start the LVGL task (call after splash) */
void display_lvgl_start(void);

/* Backlight on/off */
void display_backlight_set(uint8_t on);

/* LVGL display handle */
lv_disp_t *display_get(void);

/* Raw panel handle — opaque void* so callers don't need esp_lcd headers */
void *display_get_panel(void);

/* Lock/unlock the LVGL mutex — wrap ALL lv_* calls from outside the task */
bool display_lvgl_lock(uint32_t timeout_ms);
void display_lvgl_unlock(void);

/* Direct access to PSRAM frame buffer for splash (before LVGL task starts).
   Returns NULL if not available. Size is LCD_H_RES * LCD_V_RES pixels (uint16_t). */
void *display_get_frame_buffer(void);
