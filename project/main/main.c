/*
 * main.c — SinebyCos v1.4.0
 *
 * LOCK SCREEN: couple photo, 60s idle timeout, swipe UP to unlock → home menu
 * HOME MENU: 3 tiles — Reminders | Media | Calendar (all fit 480×480)
 * REMINDERS: add Birthday / Anniversary, stored in NVS, delete supported
 * CALENDAR: tap any date → panchang popup (today shows real data)
 * MEDIA: shows "insert SD card" if no SD
 */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "lvgl.h"
#include "display_driver.h"
#include "ui_calendar.h"
#include "splash.h"
#include "wifi_portal.h"
#include "ntp_sync.h"
#include "panchang_fetcher.h"
#include "geo_location.h"
#include "panchang_data.h"

/* Declare fonts used in this file */
LV_FONT_DECLARE(lv_font_montserrat_14);
#include "photo_img.h"  /* couple photo for lock screen */

static const char *TAG = "Main";

/* ── Design tokens ────────────────────────────────────────────── */
#define C_BG      lv_color_make(  5,  7, 18)
#define C_CARD    lv_color_make( 14, 18, 40)
#define C_CARD2   lv_color_make( 20, 26, 58)
#define C_GOLD    lv_color_make(255,200, 55)
#define C_CYAN    lv_color_make(  0,200,230)
#define C_TEXT    lv_color_make(215,220,238)
#define C_MUTED   lv_color_make( 80, 88,115)
#define C_GREEN   lv_color_make( 60,190,100)
#define C_RED     lv_color_make(210, 60, 60)
#define C_BLUE    lv_color_make( 60,140,230)

/* ── Single persistent screen ────────────────────────────────── */
static lv_obj_t *g_scr          = NULL;  /* ONE screen, reused forever */
static lv_obj_t *g_calendar_scr = NULL;  /* = g_scr when calendar is active */
static lv_obj_t *g_wish_card    = NULL;  /* birthday/anniversary wish overlay */
/* Panchang page auto-refresh: set when today's page opened but data not yet ready */
static bool g_panchang_page_pending = false;
static int  g_panchang_page_day=0, g_panchang_page_month=0,
            g_panchang_page_year=0, g_panchang_page_dow=0;

/* ── Lock screen state ────────────────────────────────────────── */
#define LOCK_TIMEOUT_S  60
static lv_obj_t *g_lock_time_lbl  = NULL;
static lv_obj_t *g_lock_date_lbl  = NULL;
static lv_obj_t *g_lock_hint_lbl  = NULL;
static lv_obj_t *g_lock_event_lbl = NULL;  /* today's event shown below date */
static bool       g_lock_cache_dirty = false; /* force redraw on next tick */
static int        g_idle_secs      = 0;
static bool       g_locked         = true;
static int        g_lock_press_y   = -1;

/* ── Reminders ────────────────────────────────────────────────── */
#define NVS_NS    "reminders"
#define MAX_REM   20
typedef struct { char label[48]; uint8_t day, month, type; } Reminder;
/* type: 0=birthday  1=anniversary */
static Reminder g_rems[MAX_REM];
static int      g_rem_count = 0;

/* Hardcoded family events — always present, merged before NVS */
static const Reminder BUILTIN_REMS[] = {
    { "Sowmya & Mallikarjun",             26, 3, 1 },  /* Mar 26 Anniversary */
    { "Mallikarjun",                     16, 8, 0 },  /* Aug 16 Birthday        */
    { "Ganesha",                          7, 8, 0 },  /* Aug  7 Birthday        */
    { "Krishna",                          3, 4, 0 },  /* Apr  3 Birthday        */
    { "Sowmya",                           7, 5, 0 },  /* May  7 Birthday        */
};
#define BUILTIN_COUNT  ((int)(sizeof(BUILTIN_REMS)/sizeof(BUILTIN_REMS[0])))

/* Wish messages shown on lock screen — indexed by type */
static const char *WISH_BDAY[] = {
    "Wishing you a day filled with joy and laughter!",
    "May all your dreams come true. Happy Birthday!",
    "Another year of wonderful memories. Celebrate!",
    "Sending lots of love on your special day!"
};
static const char *WISH_ANNI[] = {
    "Wishing you both endless love and happiness!",
    "A beautiful journey together.",
    "May your bond grow stronger with every year.",
    "Celebrating your love story today and always!"
};
#define WISH_BDAY_CNT  4
#define WISH_ANNI_CNT  4


static void rems_load(void)
{
    /* Start with hardcoded builtins */
    g_rem_count = 0;
    for (int i = 0; i < BUILTIN_COUNT && g_rem_count < MAX_REM; i++)
        g_rems[g_rem_count++] = BUILTIN_REMS[i];

    /* Append user NVS reminders */
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    if (err != ESP_OK) { ESP_LOGW(TAG,"NVS open failed: %s",esp_err_to_name(err)); return; }
    for (int i = 0; i < MAX_REM && g_rem_count < MAX_REM; i++) {
        char key[8]; snprintf(key, sizeof(key), "r%02d", i % 100);
        size_t sz = sizeof(Reminder);
        if (nvs_get_blob(h, key, &g_rems[g_rem_count], &sz) == ESP_OK)
            g_rem_count++;
    }
    nvs_close(h);
    ESP_LOGI(TAG, "Loaded %d reminders total (%d builtin)", g_rem_count, BUILTIN_COUNT);
}

static void rems_save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) { ESP_LOGE(TAG,"NVS save failed: %s",esp_err_to_name(err)); return; }
    nvs_erase_all(h);
    /* Only save USER entries (indices >= BUILTIN_COUNT) — builtins are hardcoded */
    int user_idx = 0;
    for (int i = BUILTIN_COUNT; i < g_rem_count; i++) {
        char key[8]; snprintf(key, sizeof(key), "r%02d", user_idx++ % 100);
        nvs_set_blob(h, key, &g_rems[i], sizeof(Reminder));
    }
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Saved %d user reminders to NVS", user_idx);
}
/* ── Wish card dismiss callback ──────────────────────────────── */
static void cb_dismiss_wish(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED && g_wish_card) {
        lv_obj_del(g_wish_card);
        g_wish_card = NULL;
    }
}

/* ── Navigation flags ────────────────────────────────────────── */
static volatile bool g_unlock_requested = false;
static volatile bool g_nav_to_home      = false;
static volatile bool g_nav_to_calendar  = false;
static volatile bool g_nav_to_reminders = false;
static volatile bool g_nav_to_media     = false;
static volatile bool g_nav_to_panchang  = false;
/* Clear screen for reuse — removes all children, resets to dark bg */
static void scr_clear(void)
{
    if (!g_scr) return;
    ui_calendar_deactivate(); /* stop render_month before freeing cells */
    g_calendar_scr = NULL;
    g_lock_time_lbl = NULL;
    g_lock_date_lbl = NULL;
    g_lock_hint_lbl  = NULL;
    g_lock_event_lbl = NULL;
    g_panchang_page_pending = false;
    lv_obj_set_style_bg_color(g_scr, lv_color_make(8,10,22), 0);
    lv_obj_set_style_bg_opa(g_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(g_scr, true, 0);
    lv_obj_clean(g_scr);
}

/* ── Forward declarations ─────────────────────────────────────── */
static void open_lock(void);
static void open_home(void);
static void open_calendar(void);
static void open_reminders(void);
static void open_media(void);
static void cb_open_panchang(int day, int month, int year, int dow); /* panchang page */

/* ── Shared callbacks ─────────────────────────────────────────── */
static void __attribute__((unused)) async_open_home(void *d)      { (void)d; open_home(); }
static void __attribute__((unused)) async_open_calendar(void *d)  { (void)d; open_calendar(); }
static void __attribute__((unused)) async_open_reminders(void *d) { (void)d; open_reminders(); }
static void __attribute__((unused)) async_open_media(void *d)     { (void)d; open_media(); }

static void cb_calendar(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED)
        g_nav_to_calendar  = true;
}
static void cb_reminders(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED)
        g_nav_to_reminders = true;
}
static void cb_media(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED)
        g_nav_to_media     = true;
}

/* ── Shared UI helpers ────────────────────────────────────────── */

/* Zero out the default LVGL border/scrollbar/pad that causes square corners */
static void obj_clean(lv_obj_t *o)
{
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_outline_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

/* scr_round kept for reference — screens use scr_clear() now */
static void make_header(lv_obj_t *scr, const char *title)
{
    lv_obj_t *h = lv_obj_create(scr);
    lv_obj_set_size(h, 480, 56);
    lv_obj_set_pos(h, 0, 0);
    lv_obj_set_style_bg_color(h, C_CARD, 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
    obj_clean(h);
    lv_obj_t *t = lv_label_create(h);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_color(t, C_GOLD, 0);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_14, 0);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 20, 0);
    /* separator */
    lv_obj_t *s = lv_obj_create(scr);
    lv_obj_set_size(s, 480, 1);
    lv_obj_set_pos(s, 0, 56);
    lv_obj_set_style_bg_color(s, C_GOLD, 0);
    lv_obj_set_style_bg_opa(s, 55, 0);
    obj_clean(s);
}

/* ── Swipe right to go back — added to any sub-screen ─────────── */
static int  g_swipe_press_x = -1;

static bool g_swipe_triggered = false; /* prevent double navigation */

static void cb_swipe_back(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t pt; lv_indev_get_point(indev, &pt);
    if (code == LV_EVENT_PRESSED) {
        g_swipe_press_x = pt.x;
        g_swipe_triggered = false;
        g_idle_secs = 0;
    } else if (code == LV_EVENT_PRESSING) {
        if (!g_swipe_triggered && g_swipe_press_x >= 0 && (pt.x - g_swipe_press_x) > 35) {
            g_swipe_press_x = -1;
            g_swipe_triggered = true;
            g_nav_to_home = true;
        }
    } else if (code == LV_EVENT_RELEASED) {
        g_swipe_press_x = -1;
        g_swipe_triggered = false;
    }
}

static void add_swipe_back(lv_obj_t *scr)
{
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, cb_swipe_back, LV_EVENT_PRESSED,  NULL);
    lv_obj_add_event_cb(scr, cb_swipe_back, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr, cb_swipe_back, LV_EVENT_RELEASED, NULL);
}

/* ═══════════════════════════════════════════════════════════════
 *  LOCK SCREEN — couple photo, swipe up to unlock
 * ═══════════════════════════════════════════════════════════════ */
static void lock_update_time(void)
{
    if (!g_lock_time_lbl) return;
    time_t now; time(&now); struct tm t; localtime_r(&now, &t);

    /* Only redraw when value actually changes — prevents flicker */
    static char s_last_time[16] = "";
    static char s_last_date[32] = "";
    static int  s_last_day      = -1;
    if (g_lock_cache_dirty) {
        s_last_time[0] = 0; s_last_date[0] = 0; s_last_day = -1;
        g_lock_cache_dirty = false;
    }
    int *p_last_day = &s_last_day;

    char buf[16];
    if (t.tm_year + 1900 < 2024) {
        snprintf(buf, sizeof(buf), "--:--");
    } else {
        int hr12 = t.tm_hour % 12;
        if (hr12 == 0) hr12 = 12;
        snprintf(buf, sizeof(buf), "%d:%02d %s",
                 hr12, t.tm_min, t.tm_hour < 12 ? "AM" : "PM");
    }
    if (strcmp(buf, s_last_time) != 0) {
        lv_label_set_text(g_lock_time_lbl, buf);
        strncpy(s_last_time, buf, sizeof(s_last_time)-1);
    }

    static const char *WD[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
    static const char *MO[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                "Jul","Aug","Sep","Oct","Nov","Dec"};
    char db[32];
    snprintf(db, sizeof(db), "%s, %d %s", WD[t.tm_wday], t.tm_mday, MO[t.tm_mon]);
    if (strcmp(db, s_last_date) != 0) {
        lv_label_set_text(g_lock_date_lbl, db);
        strncpy(s_last_date, db, sizeof(s_last_date)-1);
    }

    /* Refresh event banner only when day changes */
    int today_d = t.tm_mday, today_m = t.tm_mon + 1;
    if (today_d == *p_last_day) return;  /* same day — no need to refresh */
    *p_last_day = today_d;

    if (g_lock_event_lbl) {
        bool found = false;
        for (int i = 0; i < g_rem_count; i++) {
            if (g_rems[i].day == today_d && g_rems[i].month == today_m) {
                char eb[400];
                const char **wmsgs = g_rems[i].type==1 ? WISH_ANNI : WISH_BDAY;
                int wcnt = g_rems[i].type==1 ? WISH_ANNI_CNT : WISH_BDAY_CNT;
                int ep = snprintf(eb, sizeof(eb), "%s\n%s",
                    g_rems[i].type==1 ? "Happy Anniversary!" : "Happy Birthday!",
                    g_rems[i].label);
                for (int mi=0; mi<wcnt && ep<(int)sizeof(eb)-2; mi++)
                    ep += snprintf(eb+ep, sizeof(eb)-ep, "\n%s", wmsgs[mi]);
                lv_label_set_text(g_lock_event_lbl, eb);
                lv_obj_t *banner = lv_obj_get_parent(g_lock_event_lbl);
                if (banner) lv_obj_clear_flag(banner, LV_OBJ_FLAG_HIDDEN);
                found = true; break;
            }
        }
        if (!found) {
            lv_label_set_text(g_lock_event_lbl, "");
            lv_obj_t *banner = lv_obj_get_parent(g_lock_event_lbl);
            if (banner) lv_obj_add_flag(banner, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void cb_lock_touch(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t pt; lv_indev_get_point(indev, &pt);
    if (code == LV_EVENT_PRESSED) {
        g_lock_press_y = pt.y;
        g_idle_secs    = 0;
    } else if (code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED) {
        /* Swipe UP: press_y - current_y > 35px */
        if (g_lock_press_y >= 0 && (g_lock_press_y - pt.y) > 35) {
            g_lock_press_y     = -1;
            g_unlock_requested = true;
        }
        if (code == LV_EVENT_RELEASED) {
            g_lock_press_y = -1;
        }
    }
}

static void open_lock(void)
{
    scr_clear();
    lv_obj_set_style_bg_color(g_scr, lv_color_make(5,5,15), 0);
    /* touch is handled by the transparent overlay added last */

    /* Couple photo — full screen, circular mask pre-baked */
    lv_obj_t *img = lv_img_create(g_scr);
    lv_img_set_src(img, &photo_img_dsc);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *ring = lv_obj_create(g_scr);
    lv_obj_set_size(ring, 472, 472);
    lv_obj_align(ring, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(ring, C_GOLD, 0);
    lv_obj_set_style_border_width(ring, 3, 0);
    obj_clean(ring);

    lv_obj_t *top = lv_obj_create(g_scr);
    lv_obj_set_size(top, 480, 80);
    lv_obj_set_pos(top, 0, 0);
    lv_obj_set_style_bg_color(top, lv_color_make(0,0,0), 0);
    lv_obj_set_style_bg_opa(top, 140, 0);
    lv_obj_set_style_radius(top, 0, 0);
    obj_clean(top);

    g_lock_time_lbl = lv_label_create(top);
    lv_obj_set_style_text_font(g_lock_time_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(g_lock_time_lbl, lv_color_make(255,255,255), 0);
    lv_obj_align(g_lock_time_lbl, LV_ALIGN_TOP_MID, 0, 8);

    g_lock_date_lbl = lv_label_create(top);
    lv_obj_set_style_text_font(g_lock_date_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(g_lock_date_lbl, lv_color_make(200,210,230), 0);
    lv_obj_align(g_lock_date_lbl, LV_ALIGN_TOP_MID, 0, 40);

    /* Event label — today's reminder shown below date */

    lv_obj_t *bot = lv_obj_create(g_scr);
    lv_obj_set_size(bot, 480, 60);
    lv_obj_align(bot, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(bot, lv_color_make(0,0,0), 0);
    lv_obj_set_style_bg_opa(bot, 140, 0);
    lv_obj_set_style_radius(bot, 0, 0);
    obj_clean(bot);

    g_lock_hint_lbl = lv_label_create(bot);
    lv_label_set_text(g_lock_hint_lbl, LV_SYMBOL_UP "  Swipe up to unlock");
    lv_obj_set_style_text_font(g_lock_hint_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(g_lock_hint_lbl, lv_color_make(180,190,220), 0);
    lv_obj_align(g_lock_hint_lbl, LV_ALIGN_CENTER, 0, 0);

    /* Event banner — dark bg, gold text, above swipe hint */
    lv_obj_t *evt_banner = lv_obj_create(g_scr);
    lv_obj_set_size(evt_banner, 480, 160);
    lv_obj_align(evt_banner, LV_ALIGN_BOTTOM_MID, 0, -60);
    lv_obj_set_style_bg_color(evt_banner, lv_color_make(0,0,0), 0);
    lv_obj_set_style_bg_opa(evt_banner, LV_OPA_80, 0);
    lv_obj_set_style_radius(evt_banner, 0, 0);
    lv_obj_set_style_border_width(evt_banner, 0, 0);
    lv_obj_set_style_pad_all(evt_banner, 0, 0);
    lv_obj_set_scrollbar_mode(evt_banner, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(evt_banner, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(evt_banner, LV_OBJ_FLAG_HIDDEN);  /* hidden until event day */

    g_lock_event_lbl = lv_label_create(evt_banner);
    lv_obj_set_style_text_font(g_lock_event_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(g_lock_event_lbl, C_GOLD, 0);
    lv_obj_set_style_text_align(g_lock_event_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(g_lock_event_lbl, 440);
    lv_label_set_long_mode(g_lock_event_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(g_lock_event_lbl, "");
    lv_obj_align(g_lock_event_lbl, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *overlay = lv_obj_create(g_scr);
    lv_obj_set_size(overlay, 480, 480);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(overlay, 0, 0);
    obj_clean(overlay);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(overlay, cb_lock_touch, LV_EVENT_PRESSED,      NULL);
    lv_obj_add_event_cb(overlay, cb_lock_touch, LV_EVENT_PRESSING,     NULL);
    lv_obj_add_event_cb(overlay, cb_lock_touch, LV_EVENT_RELEASED,     NULL);
    lv_obj_add_event_cb(overlay, cb_lock_touch, LV_EVENT_SCROLL_BEGIN, NULL);

    /* Force full redraw on first tick — clear static caches */
    g_lock_cache_dirty = true;
    lock_update_time();
    g_locked = true;
    g_idle_secs = 0;
    g_wish_card = NULL;  /* not used anymore */

    /* Show today's event below date on lock screen */
    rems_load();
    time_t now2; time(&now2); struct tm tn; localtime_r(&now2, &tn);
    int today_d = tn.tm_mday, today_m = tn.tm_mon + 1;
    for (int wi = 0; wi < g_rem_count; wi++) {
        Reminder *r = &g_rems[wi];
        if (r->day != today_d || r->month != today_m) continue;
        /* Build message: title + name + all wish messages */
        const char **msgs = r->type == 1 ? WISH_ANNI : WISH_BDAY;
        int cnt = r->type == 1 ? WISH_ANNI_CNT : WISH_BDAY_CNT;
        char evtbuf[400];
        int epos = snprintf(evtbuf, sizeof(evtbuf), "%s\n%s",
            r->type == 1 ? "Happy Anniversary!" : "Happy Birthday!",
            r->label);
        for (int mi = 0; mi < cnt && epos < (int)sizeof(evtbuf)-2; mi++)
            epos += snprintf(evtbuf+epos, sizeof(evtbuf)-epos, "\n%s", msgs[mi]);
        if (g_lock_event_lbl) {
            lv_label_set_text(g_lock_event_lbl, evtbuf);
            /* Show banner */
            lv_obj_t *banner = lv_obj_get_parent(g_lock_event_lbl);
            if (banner) lv_obj_clear_flag(banner, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    }
    /* previous screen deleted by LVGL — clear stale pointers */
}

/* ═══════════════════════════════════════════════════════════════
 *  HOME MENU — 3 tiles, fits 480×480
 * ═══════════════════════════════════════════════════════════════ */
static void open_home(void)
{
    g_locked = false;
    g_idle_secs = 0;
    scr_clear();
    lv_obj_set_style_bg_color(g_scr, C_BG, 0);

    make_header(g_scr, "SinebyCos");

    /* Time in header */
    lv_obj_t *hdr = lv_obj_get_child(g_scr, 0);
    lv_obj_t *tl = lv_label_create(hdr);
    time_t now; time(&now); struct tm tm2; localtime_r(&now, &tm2);
    char tbuf[16]; snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tm2.tm_hour, tm2.tm_min);
    lv_label_set_text(tl, tbuf);
    lv_obj_set_style_text_color(tl, C_TEXT, 0);
    lv_obj_set_style_text_font(tl, &lv_font_montserrat_14, 0);
    lv_obj_align(tl, LV_ALIGN_RIGHT_MID, -16, 0);

    /* 3 tiles — each 440×118px, total=354+gaps, starts y=64 */
    typedef struct { const char *icon; const char *label; const char *sub;
                     lv_event_cb_t cb; } Tile;
    static const Tile tiles[] = {
        { LV_SYMBOL_CALL,  "Reminders",  "Birthday & anniversary alerts", cb_reminders },
        { LV_SYMBOL_IMAGE, "Media",      "Photos from SD card",           cb_media     },
        { LV_SYMBOL_HOME,  "Calendar",   "Panchang & date info",          cb_calendar  },
    };
    lv_color_t icols[] = { C_GREEN, C_BLUE, C_GOLD };
    int tile_h=118, tile_y=66, gap=6;

    for (int i = 0; i < 3; i++) {
        lv_obj_t *tile = lv_obj_create(g_scr);
        lv_obj_set_size(tile, 400, tile_h);
        lv_obj_align(tile, LV_ALIGN_TOP_MID, 0, tile_y + i*(tile_h+gap));
        lv_obj_set_style_bg_color(tile, i%2==0?C_CARD:C_CARD2, 0);
        lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(tile, C_MUTED, 0);
        lv_obj_set_style_border_width(tile, 1, 0);
        lv_obj_set_style_border_opa(tile, 40, 0);
        lv_obj_set_style_radius(tile, 16, 0);
        obj_clean(tile);
        lv_obj_set_style_border_width(tile, 1, 0); /* restore subtle border */
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(tile, C_CARD2, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, LV_STATE_PRESSED);

        lv_obj_t *ic = lv_obj_create(tile);
        lv_obj_set_size(ic, 56, 56);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 16, 0);
        lv_obj_set_style_bg_color(ic, icols[i], 0);
        lv_obj_set_style_bg_opa(ic, 30, 0);
        lv_obj_set_style_border_color(ic, icols[i], 0);
        lv_obj_set_style_border_width(ic, 1, 0);
        lv_obj_set_style_radius(ic, 28, 0);
        obj_clean(ic);
        lv_obj_set_style_border_width(ic, 1, 0); /* restore colored circle border */
        lv_obj_t *ico = lv_label_create(ic);
        lv_label_set_text(ico, tiles[i].icon);
        lv_obj_set_style_text_color(ico, icols[i], 0);
        lv_obj_set_style_text_font(ico, &lv_font_montserrat_14, 0);
        lv_obj_center(ico);

        lv_obj_t *lbl = lv_label_create(tile);
        lv_label_set_text(lbl, tiles[i].label);
        lv_obj_set_style_text_color(lbl, C_TEXT, 0);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 88, -14);

        lv_obj_t *sub = lv_label_create(tile);
        lv_label_set_text(sub, tiles[i].sub);
        lv_obj_set_style_text_color(sub, C_MUTED, 0);
        lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
        lv_obj_align(sub, LV_ALIGN_LEFT_MID, 88, 12);

        lv_obj_t *arr = lv_label_create(tile);
        lv_label_set_text(arr, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_color(arr, C_MUTED, 0);
        lv_obj_align(arr, LV_ALIGN_RIGHT_MID, -16, 0);

        lv_obj_add_event_cb(tile, tiles[i].cb, LV_EVENT_CLICKED, NULL);
    }

}

/* ═══════════════════════════════════════════════════════════════
 *  CALENDAR SCREEN — calendar + back button, panchang popup via ui_calendar
 * ═══════════════════════════════════════════════════════════════ */
static void open_calendar(void)
{
    g_idle_secs = 0;
    scr_clear();
    g_calendar_scr = g_scr;
    lv_obj_set_style_bg_color(g_scr, lv_color_make(8,10,22), 0);
    ui_calendar_init(g_calendar_scr);
    ui_calendar_set_panchang_cb(cb_open_panchang);
    add_swipe_back(g_calendar_scr);
}

/* ═══════════════════════════════════════════════════════════════
 *  PANCHANG PAGE — full screen, opened when calendar date tapped
 * ═══════════════════════════════════════════════════════════════ */
static const char *ENG_MONTHS_P[] = {
    "January","February","March","April","May","June",
    "July","August","September","October","November","December"
};
static const char *ENG_DAYS_P[] = {
    "Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"
};

static void open_panchang_page(int day, int month, int year, int dow)
{
    g_idle_secs = 0;
    /* Track so run_ui_loop can auto-refresh when panchang data arrives */
    g_panchang_page_day   = day;
    g_panchang_page_month = month;
    g_panchang_page_year  = year;
    g_panchang_page_dow   = dow;
    g_panchang_page_pending = false; /* will be set below if data not ready */

    scr_clear();
    lv_obj_set_style_bg_color(g_scr, lv_color_make(8,10,22), 0);

    /* Header bar */
    lv_obj_t *hdr = lv_obj_create(g_scr);
    lv_obj_set_size(hdr, 480, 62);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_style_bg_color(hdr, lv_color_make(14,18,40), 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    obj_clean(hdr);

    /* Date title in header */
    char title[64];
    snprintf(title, sizeof(title), "%s, %d %s %d",
             ENG_DAYS_P[dow % 7], day,
             ENG_MONTHS_P[(month-1) % 12], year);
    lv_obj_t *tlbl = lv_label_create(hdr);
    lv_label_set_text(tlbl, title);
    lv_obj_set_style_text_color(tlbl, C_GOLD, 0);
    lv_obj_set_style_text_font(tlbl, &lv_font_montserrat_14, 0);
    lv_obj_align(tlbl, LV_ALIGN_CENTER, 0, -8);
    /* City name below date */
    lv_obj_t *clbl = lv_label_create(hdr);
    lv_label_set_text(clbl, g_panchang.city[0] ? g_panchang.city : "Hyderabad");
    lv_obj_set_style_text_color(clbl, C_MUTED, 0);
    lv_obj_set_style_text_font(clbl, &lv_font_montserrat_14, 0);
    lv_obj_align(clbl, LV_ALIGN_CENTER, 0, 10);

    /* Gold separator */
    lv_obj_t *sep = lv_obj_create(g_scr);
    lv_obj_set_size(sep, 480, 1);
    lv_obj_set_pos(sep, 0, 62);
    lv_obj_set_style_bg_color(sep, C_GOLD, 0);
    lv_obj_set_style_bg_opa(sep, 60, 0);
    obj_clean(sep);

    bool is_today = false;
    {
        time_t now; time(&now); struct tm tn; localtime_r(&now, &tn);
        is_today = (day == tn.tm_mday && month == tn.tm_mon+1 && year == tn.tm_year+1900);
    }

    /* Scroll container for all rows */
    lv_obj_t *scroll = lv_obj_create(g_scr);
    lv_obj_set_size(scroll, 330, 360);
    lv_obj_set_pos(scroll, 75, 72);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scroll, 0, 0);
    lv_obj_set_style_pad_all(scroll, 0, 0);
    lv_obj_set_style_pad_row(scroll, 3, 0);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLL_CHAIN); /* chain horizontal swipe to g_scr */
    lv_obj_set_layout(scroll, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(scroll, LV_FLEX_FLOW_COLUMN);

    typedef struct { const char *lbl; const char *val; } PRow;
    PRow rows[28]; int nr = 0;

    if (is_today && g_panchang.data_valid) {
        /* Timings */
        if (g_panchang.sunrise[0])           rows[nr++]=(PRow){"Sunrise",        g_panchang.sunrise};
        if (g_panchang.sunset[0])            rows[nr++]=(PRow){"Sunset",         g_panchang.sunset};
        if (g_panchang.moonrise[0])          rows[nr++]=(PRow){"Moonrise",       g_panchang.moonrise};
        /* Core panchang — matches drikpanchang.com order */
        if (g_panchang.thithi[0])            rows[nr++]=(PRow){"Tithi",          g_panchang.thithi};
        if (g_panchang.nakshatra[0])         rows[nr++]=(PRow){"Nakshatra",      g_panchang.nakshatra};
        if (g_panchang.yoga[0])              rows[nr++]=(PRow){"Yoga",           g_panchang.yoga};
        if (g_panchang.karana[0])            rows[nr++]=(PRow){"Karana",         g_panchang.karana};
        if (g_panchang.masa[0])              rows[nr++]=(PRow){"Paksha",         g_panchang.masa};
        if (g_panchang.vara[0])              rows[nr++]=(PRow){"Vara",g_panchang.vara};
        /* Calendar */
        if (g_panchang.amanta_month[0])      rows[nr++]=(PRow){"Amanta Month",   g_panchang.amanta_month};
        if (g_panchang.purnimanta[0])        rows[nr++]=(PRow){"Purnimanta",     g_panchang.purnimanta};
        if (g_panchang.moonsign[0])          rows[nr++]=(PRow){"Moon Sign",      g_panchang.moonsign};
        if (g_panchang.sunsign[0])           rows[nr++]=(PRow){"Sun Sign",       g_panchang.sunsign};
        if (g_panchang.samvatsara[0])        rows[nr++]=(PRow){"Vikram Samvat",  g_panchang.samvatsara};
        if (g_panchang.shaka_samvat[0])      rows[nr++]=(PRow){"Shaka Samvat",   g_panchang.shaka_samvat};
        if (g_panchang.gujarati_samvat[0])   rows[nr++]=(PRow){"Gujarati Samvat",g_panchang.gujarati_samvat};
        if (g_panchang.pravishte[0])         rows[nr++]=(PRow){"Pravishte",      g_panchang.pravishte};
        /* Muhurta */
        if (g_panchang.abhijit[0])           rows[nr++]=(PRow){"Abhijit",        g_panchang.abhijit};
        if (g_panchang.rahu_kalam[0])        rows[nr++]=(PRow){"Rahu Kalam",     g_panchang.rahu_kalam};
        if (g_panchang.yamagandam[0])        rows[nr++]=(PRow){"Yamagandam",     g_panchang.yamagandam};
        if (g_panchang.gulika[0])            rows[nr++]=(PRow){"Gulika Kalam",   g_panchang.gulika};
    }

    if (nr == 0) {
        lv_obj_t *info = lv_label_create(scroll);
        if (is_today && g_panchang.fetching) {
            lv_label_set_text(info, "Fetching panchang data...");
            g_panchang_page_pending = true;  /* auto-refresh when data arrives */
        } else if (is_today) {
            lv_label_set_text(info, "Panchang unavailable.\nCheck WiFi connection.");
        } else {
            lv_label_set_text(info, "Panchang data available\nfor today only.");
        }
        lv_obj_set_style_text_color(info, C_MUTED, 0);
        lv_obj_set_style_text_font(info, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(info, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(info, 400);
        lv_label_set_long_mode(info, LV_LABEL_LONG_WRAP);
    }

    lv_color_t row_bg[2] = { lv_color_make(14,18,40), lv_color_make(20,26,58) };
    for (int i = 0; i < nr; i++) {
        lv_obj_t *row = lv_obj_create(scroll);
        lv_obj_set_size(row, 330, 36);
        lv_obj_set_style_bg_color(row, row_bg[i%2], 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 8, 0);
        obj_clean(row);

        /* Fixed columns: label 0..138, value 142..322 */
        lv_obj_t *ll = lv_label_create(row);
        lv_label_set_text(ll, rows[i].lbl);
        lv_obj_set_style_text_color(ll, C_MUTED, 0);
        lv_obj_set_style_text_font(ll, &lv_font_montserrat_14, 0);
        lv_obj_set_pos(ll, 6, 7);
        lv_obj_set_width(ll, 132);
        lv_label_set_long_mode(ll, LV_LABEL_LONG_DOT);

        lv_obj_t *lv2 = lv_label_create(row);
        lv_label_set_text(lv2, rows[i].val);
        lv_obj_set_style_text_color(lv2, C_TEXT, 0);
        lv_obj_set_style_text_font(lv2, &lv_font_montserrat_14, 0);
        lv_obj_set_pos(lv2, 142, 4);
        lv_obj_set_width(lv2, 182);
        lv_label_set_long_mode(lv2, LV_LABEL_LONG_WRAP);
    }

    /* Check for reminders on this date */
    for (int i = 0; i < g_rem_count; i++) {
        if (g_rems[i].day == day && g_rems[i].month == month) {
            lv_obj_t *rem_row = lv_obj_create(scroll);
            lv_obj_set_size(rem_row, 440, 36);
            lv_obj_set_style_bg_color(rem_row, lv_color_make(30,20,10), 0);
            lv_obj_set_style_bg_opa(rem_row, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(rem_row, 8, 0);
            lv_obj_set_style_border_color(rem_row, C_GOLD, 0);
            lv_obj_set_style_border_width(rem_row, 1, 0);
            obj_clean(rem_row);
            lv_obj_set_style_border_width(rem_row, 1, 0);

            lv_obj_t *ico2 = lv_label_create(rem_row);
            lv_label_set_text(ico2, g_rems[i].type==1 ? "â¥" : LV_SYMBOL_AUDIO);
            lv_obj_set_style_text_color(ico2,
                g_rems[i].type==1 ? lv_color_make(255,80,100) : C_GOLD, 0);
            lv_obj_set_style_text_font(ico2, &lv_font_montserrat_14, 0);
            lv_obj_align(ico2, LV_ALIGN_LEFT_MID, 12, 0);

            lv_obj_t *rlbl = lv_label_create(rem_row);
            lv_label_set_text(rlbl, g_rems[i].label);
            lv_obj_set_style_text_color(rlbl, C_GOLD, 0);
            lv_obj_set_style_text_font(rlbl, &lv_font_montserrat_14, 0);
            lv_obj_align(rlbl, LV_ALIGN_LEFT_MID, 36, 0);
        }
    }

    /* Swipe right goes back — only on g_scr (never deleted) */
    add_swipe_back(g_scr);
}

/* Async wrapper — called via lv_async_call from ui_calendar cell_cb */
static int s_pan_day, s_pan_month, s_pan_year, s_pan_dow;
static void __attribute__((unused)) async_open_panchang(void *d)
{
    (void)d;
    open_panchang_page(s_pan_day, s_pan_month, s_pan_year, s_pan_dow);
}
static void cb_open_panchang(int day, int month, int year, int dow)
{
    s_pan_day = day; s_pan_month = month;
    s_pan_year = year; s_pan_dow = dow;
    g_nav_to_panchang = true;
}

/* ═══════════════════════════════════════════════════════════════
 *  MEDIA SCREEN
 * ═══════════════════════════════════════════════════════════════ */
static void open_media(void)
{
    g_idle_secs = 0;
    scr_clear();
    lv_obj_set_style_bg_color(g_scr, C_BG, 0);
    make_header(g_scr, "Media");

    lv_obj_t *card = lv_obj_create(g_scr);
    lv_obj_set_size(card, 400, 260);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, -20);
    lv_obj_set_style_bg_color(card, C_CARD, 0);
    lv_obj_set_style_border_color(card, C_MUTED, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 16, 0);
    obj_clean(card);
    lv_obj_set_style_border_width(card, 1, 0);

    lv_obj_t *ico = lv_label_create(card);
    lv_label_set_text(ico, LV_SYMBOL_SD_CARD);
    lv_obj_set_style_text_font(ico, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ico, C_MUTED, 0);
    lv_obj_align(ico, LV_ALIGN_TOP_MID, 0, 28);

    lv_obj_t *t1 = lv_label_create(card);
    lv_label_set_text(t1, "No SD Card Detected");
    lv_obj_set_style_text_color(t1, C_TEXT, 0);
    lv_obj_set_style_text_font(t1, &lv_font_montserrat_14, 0);
    lv_obj_align(t1, LV_ALIGN_TOP_MID, 0, 80);

    lv_obj_t *t2 = lv_label_create(card);
    lv_label_set_text(t2, "Insert a microSD card loaded\nwith JPG images to browse photos.\n\nOnly JPG/JPEG format supported.");
    lv_obj_set_style_text_color(t2, C_MUTED, 0);
    lv_obj_set_style_text_font(t2, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(t2, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(t2, 360);
    lv_label_set_long_mode(t2, LV_LABEL_LONG_WRAP);
    lv_obj_align(t2, LV_ALIGN_TOP_MID, 0, 108);

    add_swipe_back(g_scr);  /* only on persistent g_scr, never on children */
}

/* ═══════════════════════════════════════════════════════════════
 *  REMINDERS SCREEN
 * ═══════════════════════════════════════════════════════════════ */
static void __attribute__((unused)) cb_del_rem(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    /* Only allow deleting user entries — builtins (0..BUILTIN_COUNT-1) are protected */
    if (idx < BUILTIN_COUNT || idx >= g_rem_count) return;
    for (int j = idx; j < g_rem_count-1; j++) g_rems[j] = g_rems[j+1];
    g_rem_count--;
    rems_save();
    g_nav_to_reminders = true;
}

static void open_reminders(void)
{
    g_idle_secs = 0;
    rems_load();
    scr_clear();
    lv_obj_set_style_bg_color(g_scr, C_BG, 0);
    make_header(g_scr, "Reminders");

    static const char *MON[]={"","Jan","Feb","Mar","Apr","May","Jun",
                                "Jul","Aug","Sep","Oct","Nov","Dec"};
    static const char *TSTR[]={"Birthday","Anniversary"};
    lv_color_t TCOL[]={C_GREEN,C_BLUE};

    if (g_rem_count == 0) {
        lv_obj_t *emp = lv_label_create(g_scr);
        lv_label_set_text(emp, "No reminders set.");
        lv_obj_set_style_text_color(emp, C_MUTED, 0);
        lv_obj_set_style_text_font(emp, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(emp, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(emp, LV_ALIGN_CENTER, 0, 0);
    } else {
        lv_obj_t *list = lv_obj_create(g_scr);
        lv_obj_set_size(list, 320, 360);
        lv_obj_set_pos(list, 80, 66);  /* x=80: safe from y=66 circle boundary */
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
        obj_clean(list);
        lv_obj_set_style_pad_row(list, 5, 0);
        lv_obj_set_layout(list, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);


        for (int i = 0; i < g_rem_count; i++) {
            Reminder *r = &g_rems[i];
            lv_obj_t *row = lv_obj_create(list);
            lv_obj_set_size(row, 320, 54);
            lv_obj_set_style_bg_color(row, i%2==0?C_CARD:C_CARD2, 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(row, 10, 0);
            obj_clean(row);

            uint8_t t2 = r->type < 2 ? r->type : 0;
            lv_obj_t *dot = lv_obj_create(row);
            lv_obj_set_size(dot, 8, 8);
            lv_obj_align(dot, LV_ALIGN_LEFT_MID, 8, 0);
            lv_obj_set_style_bg_color(dot, TCOL[t2], 0);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            obj_clean(dot);

            lv_obj_t *nm = lv_label_create(row);
            lv_label_set_text(nm, r->label);
            lv_obj_set_style_text_color(nm, C_TEXT, 0);
            lv_obj_set_style_text_font(nm, &lv_font_montserrat_14, 0);
            lv_obj_set_width(nm, 270);
            lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
            lv_obj_align(nm, LV_ALIGN_LEFT_MID, 24, -9);

            uint8_t m = (r->month>=1&&r->month<=12)?r->month:1;
            char db[40];
            snprintf(db, sizeof(db), "%s %d - %s", MON[m], r->day, TSTR[t2]);
            lv_obj_t *dt = lv_label_create(row);
            lv_label_set_text(dt, db);
            lv_obj_set_style_text_color(dt, C_MUTED, 0);
            lv_obj_set_style_text_font(dt, &lv_font_montserrat_14, 0);
            lv_obj_align(dt, LV_ALIGN_LEFT_MID, 24, 10);

        }
    }

    add_swipe_back(g_scr);
}

/* ═══════════════════════════════════════════════════════════════
 *  app_open_menu — called from ui_calendar long-press
 * ═══════════════════════════════════════════════════════════════ */
void app_open_menu(void) { g_nav_to_home = true; }

/* ═══════════════════════════════════════════════════════════════
 *  UI LOOP — lock timeout + calendar update
 * ═══════════════════════════════════════════════════════════════ */
static void ntp_task(void *arg)
{
    /* Small delay to let DHCP/DNS settle after WiFi connect */
    vTaskDelay(pdMS_TO_TICKS(1500));

    ntp_init();

    /* Try up to 4 rounds; reinit SNTP each round to force fresh DNS */
    for (int attempt = 0; attempt < 4; attempt++) {
        if (ntp_wait_sync(12000)) break;
        ESP_LOGW("NTP", "Sync timeout attempt %d, reiniting...", attempt+1);
        ntp_deinit();
        vTaskDelay(pdMS_TO_TICKS(2000));
        ntp_init();
    }

    /* Verify time valid */
    time_t now; time(&now);
    struct tm tnow; localtime_r(&now, &tnow);
    if (tnow.tm_year + 1900 < 2024) {
        ESP_LOGW("NTP", "Time still invalid after all retries");
        vTaskDelay(pdMS_TO_TICKS(3000));
        ntp_deinit();
        ntp_init();
        ntp_wait_sync(20000);
    }

    /* DNS ready — auto-detect city, then fetch panchang */
    geo_location_fetch();
    vTaskDelay(pdMS_TO_TICKS(300));
    panchang_fetch_async();
    vTaskDelete(NULL);
}

static void run_ui_loop(void)
{
    int sec_ticks = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(30));

        /* Navigation flags — ALL screen switches handled here with mutex */
        if (g_unlock_requested || g_nav_to_home || g_nav_to_calendar ||
            g_nav_to_reminders || g_nav_to_media || g_nav_to_panchang) {
            if (display_lvgl_lock(20)) {   /* 20ms max wait, retry next cycle */
                if (g_unlock_requested || g_nav_to_home) {
                    g_unlock_requested = false; g_nav_to_home = false;
                    open_home();
                } else if (g_nav_to_calendar) {
                    g_nav_to_calendar = false;
                    open_calendar();
                } else if (g_nav_to_reminders) {
                    g_nav_to_reminders = false;
                    open_reminders();
                } else if (g_nav_to_media) {
                    g_nav_to_media = false;
                    open_media();
                } else if (g_nav_to_panchang) {
                    g_nav_to_panchang = false;
                    open_panchang_page(s_pan_day, s_pan_month, s_pan_year, s_pan_dow);
                }
                display_lvgl_unlock();
                sec_ticks = 0;
            }
            continue;
        }

        /* Panchang pending refresh — check every 30ms for fast update */
        if (g_panchang_page_pending && g_panchang.data_valid) {
            if (display_lvgl_lock(100)) {
                g_panchang_page_pending = false;
                open_panchang_page(g_panchang_page_day, g_panchang_page_month,
                                   g_panchang_page_year, g_panchang_page_dow);
                display_lvgl_unlock();
            }
            continue;
        }

        /* 1-second tasks */
        if (++sec_ticks < 33) continue;  /* 33 * 30ms ≈ 1 second */
        sec_ticks = 0;

        if (!display_lvgl_lock(100)) continue;

        if (g_locked) {
            lock_update_time();
        } else {
            g_idle_secs++;
            if (g_idle_secs >= LOCK_TIMEOUT_S) {
                open_lock();
                display_lvgl_unlock();
                continue;
            }
            if (g_calendar_scr && lv_scr_act() == g_calendar_scr) {
                ui_calendar_update();
            }

        }
        display_lvgl_unlock();
    }
}

/* ═══════════════════════════════════════════════════════════════
 *  app_main
 * ═══════════════════════════════════════════════════════════════ */

void app_main(void)
{
    ESP_LOGI(TAG, "SBC-FW v1.4.0 boot");
    ESP_ERROR_CHECK(nvs_flash_init());

    /* One-time NVS cleanup: erase the reminders namespace so any builtins
     * incorrectly saved in previous firmware are removed. Then rems_load()
     * will start fresh (builtins from code + no user entries). */
    {
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    rems_load(); /* loads builtins only after NVS wipe */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    display_init();
    /* Splash BEFORE LVGL starts — draw directly to frame buffer,
     * hold for 5s, then LVGL takes over cleanly */
    splash_show(NULL);  /* NULL = no LVGL screen, frame buffer only */
    display_lvgl_start();  /* start LVGL task after splash */

    /* Create the ONE persistent screen — never deleted */
    while (!display_lvgl_lock(500)) vTaskDelay(pdMS_TO_TICKS(50));
    g_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(g_scr, lv_color_make(5,5,15), 0);
    lv_obj_set_style_bg_opa(g_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(g_scr, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(g_scr, true, 0);
    lv_obj_set_scrollbar_mode(g_scr, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(g_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_scr_load(g_scr);
    display_lvgl_unlock();

    /* WiFi screen */
    lv_obj_t *ws = NULL;
    while (!display_lvgl_lock(500)) vTaskDelay(pdMS_TO_TICKS(50));
    ws = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(ws, C_BG, 0);
    lv_obj_set_style_bg_opa(ws, LV_OPA_COVER, 0);
    lv_scr_load(ws);
    display_lvgl_unlock();
    vTaskDelay(pdMS_TO_TICKS(80));

    if (wifi_has_saved_creds()) {
        /* Show connecting status */
        lv_obj_t *wlbl = NULL;
        if (display_lvgl_lock(500)) {
            wlbl = lv_label_create(ws);
            lv_label_set_text(wlbl, LV_SYMBOL_WIFI " Connecting to WiFi...");
            lv_obj_set_style_text_color(wlbl, lv_color_make(255,200,60), 0);
            lv_obj_set_style_text_font(wlbl, &lv_font_montserrat_14, 0);
            lv_obj_align(wlbl, LV_ALIGN_CENTER, 0, 0);
            display_lvgl_unlock();
        }
        bool ok = wifi_connect_saved();
        if (!ok) {
            /* First attempt failed — update label and retry once more */
            if (wlbl && display_lvgl_lock(500)) {
                lv_label_set_text(wlbl, LV_SYMBOL_WARNING " WiFi failed, retrying...");
                lv_obj_set_style_text_color(wlbl, lv_color_make(255,120,40), 0);
                display_lvgl_unlock();
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
            ok = wifi_connect_saved();
        }
        if (!ok) {
            /* Both attempts failed — clear bad creds, go to setup portal */
            ESP_LOGW("WiFi", "Saved creds failed twice — clearing NVS, launching portal");
            /* Wipe wrong credentials from NVS */
            { nvs_handle_t _h;
              if(nvs_open("wifi_cfg",NVS_READWRITE,&_h)==ESP_OK){
                nvs_erase_key(_h,"ssid"); nvs_erase_key(_h,"pass");
                nvs_commit(_h); nvs_close(_h);
              }
            }
            if (wlbl && display_lvgl_lock(500)) {
                lv_label_set_text(wlbl,
                    LV_SYMBOL_WARNING " WiFi failed!\nConnect to:\n"
                    LV_SYMBOL_WIFI " SinebyCos-Setup\nOpen 192.168.4.1");
                lv_obj_set_style_text_color(wlbl, lv_color_make(255,80,80), 0);
                lv_obj_set_style_text_align(wlbl, LV_TEXT_ALIGN_CENTER, 0);
                display_lvgl_unlock();
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
            wifi_portal_run();
            wifi_connect_saved();
        }
    } else {
        if (display_lvgl_lock(500)) {
            lv_obj_t *card = lv_obj_create(ws);
            lv_obj_set_size(card, 360, 200);
            lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
            lv_obj_set_style_bg_color(card, C_CARD, 0);
            lv_obj_set_style_border_color(card, C_GOLD, 0);
            lv_obj_set_style_border_width(card, 1, 0);
            lv_obj_set_style_radius(card, 12, 0);
            lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
            lv_obj_t *t = lv_label_create(card);
            lv_label_set_text(t, "WiFi Setup\n\nConnect to:\n"
                LV_SYMBOL_WIFI " SinebyCos-Setup\n\nOpen 192.168.4.1");
            lv_obj_set_style_text_color(t, C_TEXT, 0);
            lv_obj_set_style_text_font(t, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_center(t);
            display_lvgl_unlock();
        }
        wifi_portal_run();
        wifi_connect_saved();
    }

    /* Start NTP sync in background — lock screen shows immediately */
    xTaskCreate(ntp_task, "ntp", 6144, NULL, 3, NULL);

    /* Switch back to g_scr, delete wifi screen, show lock screen */
    while (!display_lvgl_lock(2000)) vTaskDelay(pdMS_TO_TICKS(100));
    lv_scr_load(g_scr);          /* make g_scr active again */
    lv_obj_del(ws);              /* delete wifi screen now that g_scr is active */
    open_lock();
    display_lvgl_unlock();
    ESP_LOGI(TAG, "Boot complete");
    run_ui_loop();
}