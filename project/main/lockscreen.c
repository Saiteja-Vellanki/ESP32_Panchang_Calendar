/*
 * lockscreen.c — Full-screen clock / lock screen
 *
 * - Shows large time + date on a dark screen
 * - Swipe UP anywhere to reveal calendar
 * - After 30s of no touch on calendar, returns to lock screen
 * - Panchang summary shown at bottom of lock screen if data valid
 */
#include "lockscreen.h"
#include "panchang_data.h"
#include "lvgl.h"
#include "esp_log.h"
#include <time.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "Lock";

#define LOCK_TIMEOUT_S  30
#define SWIPE_THRESH    60   /* px upward to unlock */

/* Colors */
#define LC_BG       lv_color_make(  5,  7, 18)
#define LC_TIME     lv_color_make(255,255,255)
#define LC_DATE     lv_color_make(180,185,210)
#define LC_HINT     lv_color_make( 80, 86,110)
#define LC_PDATA    lv_color_make(200,210,240)
#define LC_GOLD     lv_color_make(255,200, 55)

/* State */
static lv_obj_t *s_lock_scr   = NULL;
static lv_obj_t *s_cal_scr    = NULL;
static lv_obj_t *s_lbl_time   = NULL;
static lv_obj_t *s_lbl_date   = NULL;
static lv_obj_t *s_lbl_panch  = NULL;
static lv_obj_t *s_lbl_hint   = NULL;

static bool  s_lock_active    = false;
static int   s_idle_secs      = 0;
static int   s_press_y        = -1;

/* ── helpers ─────────────────────────────────────────────────── */
static void lock_update_time(void)
{
    if (!s_lbl_time || !s_lbl_date) return;
    time_t now; time(&now);
    struct tm t; localtime_r(&now, &t);

    char buf[32];
    snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
    lv_label_set_text(s_lbl_time, buf);

    static const char *WDAY[] = {"Sunday","Monday","Tuesday","Wednesday",
                                  "Thursday","Friday","Saturday"};
    static const char *MON[]  = {"January","February","March","April","May","June",
                                  "July","August","September","October","November","December"};
    snprintf(buf, sizeof(buf), "%s, %d %s", WDAY[t.tm_wday], t.tm_mday, MON[t.tm_mon]);
    lv_label_set_text(s_lbl_date, buf);
}

static void lock_update_panchang(void)
{
    if (!s_lbl_panch) return;
    if (!g_panchang.data_valid) {
        lv_label_set_text(s_lbl_panch, g_panchang.fetching ? "Loading panchang..." : "");
        return;
    }
    char buf[256] = "";
    if (g_panchang.thithi[0])
        snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf),
                 "%s  |  ", g_panchang.thithi);
    if (g_panchang.nakshatra[0])
        snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf),
                 "%s", g_panchang.nakshatra);
    if (g_panchang.sunrise[0])
        snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf),
                 "\n\xe2\x98\x80 %s    \xe2\x98\xbd %s", /* ☀ moon symbols */
                 g_panchang.sunrise,
                 g_panchang.sunset[0] ? g_panchang.sunset : "—");
    lv_label_set_text(s_lbl_panch, buf);
}

static void show_lockscreen(void)
{
    s_lock_active = true;
    s_idle_secs   = 0;
    lock_update_time();
    lock_update_panchang();
    lv_scr_load_anim(s_lock_scr, LV_SCR_LOAD_ANIM_FADE_ON, 300, 0, false);
    ESP_LOGI(TAG, "Locked");
}

static void show_calendar(void)
{
    s_lock_active = false;
    s_idle_secs   = 0;
    lv_scr_load_anim(s_cal_scr, LV_SCR_LOAD_ANIM_MOVE_TOP, 300, 0, false);
    ESP_LOGI(TAG, "Unlocked");
}

/* ── touch callbacks on lock screen ─────────────────────────── */
static void lock_touch_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);

    if (code == LV_EVENT_PRESSED) {
        s_press_y = pt.y;
    } else if (code == LV_EVENT_RELEASED) {
        if (s_press_y >= 0) {
            int dy = s_press_y - pt.y;   /* positive = swipe up */
            if (dy > SWIPE_THRESH) {
                show_calendar();
            }
        }
        s_press_y = -1;
    }
}

/* ── public API ─────────────────────────────────────────────── */
void lockscreen_init(lv_obj_t *cal_scr)
{
    s_cal_scr = cal_scr;

    /* Build lock screen object (not loaded yet) */
    s_lock_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_lock_scr, LC_BG, 0);
    lv_obj_set_style_bg_opa(s_lock_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_lock_scr, 0, 0);
    lv_obj_clear_flag(s_lock_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_lock_scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_lock_scr, lock_touch_cb, LV_EVENT_PRESSED,  NULL);
    lv_obj_add_event_cb(s_lock_scr, lock_touch_cb, LV_EVENT_RELEASED, NULL);

    /* Large time label — centred, y=140 */
    s_lbl_time = lv_label_create(s_lock_scr);
    lv_obj_set_style_text_color(s_lbl_time, LC_TIME, 0);
    lv_obj_set_style_text_font(s_lbl_time, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_lbl_time, "00:00");
    lv_obj_set_style_text_letter_space(s_lbl_time, 4, 0);
    lv_obj_align(s_lbl_time, LV_ALIGN_TOP_MID, 0, 130);

    /* Date label */
    s_lbl_date = lv_label_create(s_lock_scr);
    lv_obj_set_style_text_color(s_lbl_date, LC_DATE, 0);
    lv_obj_set_style_text_font(s_lbl_date, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_lbl_date, "");
    lv_obj_align(s_lbl_date, LV_ALIGN_TOP_MID, 0, 200);

    /* Gold divider line */
    lv_obj_t *line = lv_obj_create(s_lock_scr);
    lv_obj_set_size(line, 200, 1);
    lv_obj_set_style_bg_color(line, LC_GOLD, 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(line, 0, 0);
    lv_obj_set_style_radius(line, 0, 0);
    lv_obj_align(line, LV_ALIGN_TOP_MID, 0, 232);

    /* Panchang summary */
    s_lbl_panch = lv_label_create(s_lock_scr);
    lv_obj_set_style_text_color(s_lbl_panch, LC_PDATA, 0);
    lv_obj_set_style_text_font(s_lbl_panch, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_lbl_panch, "");
    lv_label_set_long_mode(s_lbl_panch, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_lbl_panch, 360);
    lv_obj_align(s_lbl_panch, LV_ALIGN_TOP_MID, 0, 248);

    /* Swipe hint */
    s_lbl_hint = lv_label_create(s_lock_scr);
    lv_obj_set_style_text_color(s_lbl_hint, LC_HINT, 0);
    lv_obj_set_style_text_font(s_lbl_hint, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_lbl_hint, "\xe2\x86\x91  swipe up for calendar");  /* ↑ */
    lv_obj_align(s_lbl_hint, LV_ALIGN_BOTTOM_MID, 0, -24);

    lock_update_time();
    lock_update_panchang();

    /* Caller must call lv_scr_load(s_lock_scr) after releasing mutex */
    s_lock_active = true;
    ESP_LOGI(TAG, "Lock screen ready");
}

void lockscreen_tick(void)
{
    if (s_lock_active) {
        /* Update clock every second */
        lock_update_time();
        lock_update_panchang();
    } else {
        s_idle_secs++;
        if (s_idle_secs >= LOCK_TIMEOUT_S) {
            show_lockscreen();
        }
    }
}

bool lockscreen_active(void)
{
    return s_lock_active;
}

lv_obj_t *lockscreen_get_scr(void) { return s_lock_scr; }

void lockscreen_touch_activity(void)
{
    if (!s_lock_active) {
        s_idle_secs = 0;
    }
}
