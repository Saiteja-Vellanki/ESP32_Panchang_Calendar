/**
 * lv_conf.h - LVGL Configuration for Telugu Calendar
 */
#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

/* Color depth */
#define LV_COLOR_DEPTH     16
#define LV_COLOR_16_SWAP    1

/*
 * LVGL internal heap.
 * Telugu glyph rendering (draw_letter_normal) allocates a temporary
 * row-buffer per glyph via lv_mem_buf_get(). With 128KB this exhausts
 * quickly when many labels are on screen, causing the rendering loop to
 * spin waiting for memory → watchdog triggers.
 * 512KB in PSRAM is plenty and costs nothing on our 8MB chip.
 */
#define LV_MEM_SIZE        (512UL * 1024UL)

/* Use SPIRAM for LVGL heap so internal RAM is free for tasks */
#define LV_MEM_CUSTOM       1
#define LV_MEM_CUSTOM_INCLUDE "esp_heap_caps.h"
#define LV_MEM_CUSTOM_ALLOC(size)   heap_caps_malloc((size), MALLOC_CAP_SPIRAM | MALLOC_CAP_32BIT)
#define LV_MEM_CUSTOM_FREE          heap_caps_free
#define LV_MEM_CUSTOM_REALLOC(p,s)  heap_caps_realloc((p),(s), MALLOC_CAP_SPIRAM | MALLOC_CAP_32BIT)

/*
 * Refresh period: 33ms = 30fps.
 * Do NOT use 10ms — the LVGL task will consume the entire CPU and
 * starve IDLE1, triggering the watchdog even with WDT disabled.
 */
#define LV_DISP_DEF_REFR_PERIOD    33

/* No anti-aliasing — halves per-glyph render cost */
#define LV_DRAW_ANTIALIAS           0

/* Draw task stack: more room for Telugu glyph temp buffers */
#define LV_ATTRIBUTE_TASK_DEF_PRIORITY   3

/* ── Fonts ──────────────────────────────────────────────── */
#define LV_FONT_MONTSERRAT_10   0
#define LV_FONT_MONTSERRAT_12   0
#define LV_FONT_MONTSERRAT_14   1   /* kept as fallback */
#define LV_FONT_MONTSERRAT_16   0
#define LV_FONT_MONTSERRAT_20   0
#define LV_FONT_DEFAULT         &lv_font_montserrat_14

/* ── Widgets — only what we use ─────────────────────────── */
#define LV_USE_ARC        0
#define LV_USE_BAR        0
#define LV_USE_BTN        0
#define LV_USE_BTNMATRIX  0
#define LV_USE_CANVAS     1   /* REQUIRED for splash screen */
#define LV_USE_CHECKBOX   0
#define LV_USE_DROPDOWN   0
#define LV_USE_IMG        1
#define LV_USE_LABEL      1
#define LV_USE_LINE       0
#define LV_USE_ROLLER     0
#define LV_USE_SLIDER     0
#define LV_USE_SWITCH     0
#define LV_USE_TEXTAREA   0
#define LV_USE_TABLE      0
#define LV_USE_TABVIEW    0
#define LV_USE_TILEVIEW   0
#define LV_USE_WIN        0
#define LV_USE_SPAN       0
#define LV_USE_SPINBOX    0
#define LV_USE_SPINNER    0
#define LV_USE_LED        0
#define LV_USE_METER      0
#define LV_USE_MSGBOX     0
#define LV_USE_CHART      0
#define LV_USE_COLORWHEEL 0
#define LV_USE_IMGBTN     0
#define LV_USE_KEYBOARD   0
#define LV_USE_LIST       0
#define LV_USE_MENU       0
#define LV_USE_QRCODE     0

/* Layouts used by notif_bar drawer and panchang card */
#define LV_USE_FLEX       1
#define LV_USE_GRID       0

/* Animation — needed for drawer and card slide */
#define LV_USE_ANIMATION  1

/* FreeRTOS OS abstraction */
#define LV_USE_OS         LV_OS_FREERTOS

/* Logging */
#define LV_USE_LOG        1
#define LV_LOG_LEVEL      LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF     1

#define LV_USE_PERF_MONITOR 0
#define LV_USE_MEM_MONITOR  0

#endif /* LV_CONF_H */
