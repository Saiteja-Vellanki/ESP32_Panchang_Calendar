/*
 * notif_bar.c — Solid opaque status bar + pull-down notification drawer
 *
 * Always-visible bar (24px, fully opaque dark):
 *   [HH:MM]   [⌄ pull]   [WiFi ●]
 *
 * Pull down (tap bar or drag down) → drawer slides down 200px:
 *   ┌─────────────────────────────────────────┐
 *   │  HH:MM  DD Mon YYYY     WiFi: SSID  ✕  │
 *   │─────────────────────────────────────────│
 *   │  Upcoming Events                        │
 *   │  ★  Ravi Birthday  — Today!             │
 *   │  ●  Anniversary    — 3 days             │
 *   │  ────────────────────────────────────   │
 *   │        ▲  swipe up to dismiss           │
 *   └─────────────────────────────────────────┘
 */
#include "notif_bar.h"
#include "wifi_portal.h"
#include "ntp_sync.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>



/* ── Design tokens ─────────────────────────────────────────── */
#define W            480
#define BAR_H         24
#define DRAWER_H     210
#define DRAWER_CLOSED (-DRAWER_H)
#define DRAWER_OPEN    0

#define C_BAR_BG      lv_color_make(  8, 10, 22)
#define C_DRAWER_BG   lv_color_make( 11, 14, 32)
#define C_BORDER      lv_color_make( 38, 44, 80)
#define C_GOLD        lv_color_make(255,200, 60)
#define C_WHITE       lv_color_make(220,225,240)
#define C_MUTED       lv_color_make( 90, 96,120)
#define C_GREEN       lv_color_make( 72,210, 96)
#define C_RED         lv_color_make(255, 70, 70)
#define C_TODAY_EV    lv_color_make(255,200, 60)
#define C_SOON_EV     lv_color_make(140,220,180)

/* ── Events ─────────────────────────────────────────────────── */
#define MAX_EV 32
typedef struct { int m, d; const char *lbl; } Ev;
static Ev   s_ev[MAX_EV];
static int  s_ecount = 0;

/* ── Widgets ─────────────────────────────────────────────────── */
static lv_obj_t *s_bar        = NULL;
static lv_obj_t *s_bar_time   = NULL;
static lv_obj_t *s_bar_wifi   = NULL;
static lv_obj_t *s_drawer     = NULL;   /* slides from y=-210 to y=0 */
static lv_obj_t *s_drw_time   = NULL;
static lv_obj_t *s_drw_date   = NULL;
static lv_obj_t *s_drw_wifi   = NULL;
static lv_obj_t *s_drw_list   = NULL;   /* event list container */

static bool  s_open      = false;
static int   s_drag_y0   = -1;
static bool  s_dragged   = false;

/* ── Helpers ─────────────────────────────────────────────────── */
static int days_until(int em, int ed, struct tm *t)
{
    int y = t->tm_year + 1900;
    /* Build event date this year */
    struct tm et = {0};
    et.tm_year = y - 1900; et.tm_mon = em - 1; et.tm_mday = ed;
    mktime(&et);
    int diff = et.tm_yday - t->tm_yday;
    if (diff < 0) diff += 365;
    return diff;
}

static lv_obj_t *make_label(lv_obj_t *p, const char *txt,
                             lv_color_t c, const lv_font_t *f)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
    return l;
}

/* ── Refresh event list inside drawer ───────────────────────── */
static void refresh_event_list(struct tm *t)
{
    if (!s_drw_list) return;
    lv_obj_clean(s_drw_list);

    typedef struct { int d; const char *l; } Near;
    Near near[MAX_EV]; int nc = 0;
    for (int i = 0; i < s_ecount; i++) {
        int d = days_until(s_ev[i].m, s_ev[i].d, t);
        if (d <= 30) { near[nc].d = d; near[nc].l = s_ev[i].lbl; nc++; }
    }
    /* Sort ascending */
    for (int i = 0; i < nc-1; i++)
        for (int j = i+1; j < nc; j++)
            if (near[j].d < near[i].d) { Near tmp=near[i]; near[i]=near[j]; near[j]=tmp; }

    if (nc == 0) {
        make_label(s_drw_list, "No events in next 30 days",
                   C_MUTED, &lv_font_montserrat_14);
        return;
    }

    static char buf[80];
    for (int i = 0; i < nc && i < 6; i++) {
        if (near[i].d == 0)
            snprintf(buf, sizeof(buf), "★  %s  —  Today!", near[i].l);
        else if (near[i].d == 1)
            snprintf(buf, sizeof(buf), "●  %s  —  Tomorrow", near[i].l);
        else
            snprintf(buf, sizeof(buf), "●  %s  —  %d days", near[i].l, near[i].d);

        lv_obj_t *l = make_label(s_drw_list, buf,
            near[i].d == 0 ? C_TODAY_EV : C_SOON_EV,
            &lv_font_montserrat_14);
        lv_obj_set_width(l, W - 24);
        lv_obj_set_style_pad_bottom(l, 5, 0);
    }
}

/* ── Open/close drawer ──────────────────────────────────────── */
static void set_drawer_y(void *obj, int32_t y) { lv_obj_set_y((lv_obj_t*)obj, y); }

static void drawer_open(void)
{
    if (s_open) return;
    s_open = true;
    struct tm t = {0}; ntp_get_local_time(&t);
    refresh_event_list(&t);
    lv_anim_t a; lv_anim_init(&a);
    lv_anim_set_var(&a, s_drawer);
    lv_anim_set_values(&a, DRAWER_CLOSED, DRAWER_OPEN);
    lv_anim_set_time(&a, 260);
    lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)set_drawer_y);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void drawer_close(void)
{
    if (!s_open) return;
    s_open = false;
    lv_anim_t a; lv_anim_init(&a);
    lv_anim_set_var(&a, s_drawer);
    lv_anim_set_values(&a, DRAWER_OPEN, DRAWER_CLOSED);
    lv_anim_set_time(&a, 200);
    lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)set_drawer_y);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_start(&a);
}

/* ── Touch on bar ───────────────────────────────────────────── */
static void bar_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lv_point_t p; lv_indev_get_point(lv_indev_get_act(), &p);
        s_drag_y0 = p.y; s_dragged = false;
    }
    else if (code == LV_EVENT_PRESSING) {
        if (s_drag_y0 < 0) return;
        lv_point_t p; lv_indev_get_point(lv_indev_get_act(), &p);
        if (!s_dragged && (p.y - s_drag_y0) > 20) {
            s_dragged = true; s_drag_y0 = -1;
            drawer_open();
        }
    }
    else if (code == LV_EVENT_RELEASED) { s_drag_y0 = -1; }
    else if (code == LV_EVENT_CLICKED && !s_dragged) { drawer_open(); }
}

/* ── Touch on drawer ────────────────────────────────────────── */
static void drw_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lv_point_t p; lv_indev_get_point(lv_indev_get_act(), &p);
        s_drag_y0 = p.y; s_dragged = false;
    }
    else if (code == LV_EVENT_PRESSING) {
        if (s_drag_y0 < 0) return;
        lv_point_t p; lv_indev_get_point(lv_indev_get_act(), &p);
        if (!s_dragged && (s_drag_y0 - p.y) > 20) {
            s_dragged = true; s_drag_y0 = -1;
            drawer_close();
        }
    }
    else if (code == LV_EVENT_RELEASED) { s_drag_y0 = -1; }
}

static void close_cb(lv_event_t *e) { drawer_close(); }

/* ── Public API ─────────────────────────────────────────────── */
void notif_bar_add_event(int month, int day, const char *label)
{
    if (s_ecount >= MAX_EV) return;
    s_ev[s_ecount++] = (Ev){month, day, label};
}

void notif_bar_init(lv_obj_t *screen)
{
    /* ══ Status bar — fully opaque, always on top ══════════════ */
    s_bar = lv_obj_create(screen);
    lv_obj_set_size(s_bar, W, BAR_H);
    lv_obj_set_pos(s_bar, 0, 0);
    lv_obj_set_style_bg_color(s_bar, C_BAR_BG, 0);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_bar, 0, 0);
    lv_obj_set_style_border_width(s_bar, 0, 0);
    lv_obj_set_style_border_side(s_bar, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(s_bar, C_BORDER, 0);
    lv_obj_set_style_border_width(s_bar, 1, 0);
    lv_obj_set_style_pad_all(s_bar, 0, 0);
    lv_obj_set_scrollbar_mode(s_bar, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_bar, bar_cb, LV_EVENT_PRESSED,  NULL);
    lv_obj_add_event_cb(s_bar, bar_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_bar, bar_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_bar, bar_cb, LV_EVENT_CLICKED,  NULL);

    /* Time */
    s_bar_time = make_label(s_bar, "00:00", C_GOLD, &lv_font_montserrat_14);
    lv_obj_align(s_bar_time, LV_ALIGN_LEFT_MID, 6, 0);

    /* Pull hint chevron */
    lv_obj_t *hint = make_label(s_bar, LV_SYMBOL_DOWN, C_MUTED, &lv_font_montserrat_14);
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 0);

    /* WiFi dot */
    s_bar_wifi = make_label(s_bar, LV_SYMBOL_WIFI, C_MUTED, &lv_font_montserrat_14);
    lv_obj_align(s_bar_wifi, LV_ALIGN_RIGHT_MID, -6, 0);

    /* ══ Drawer — starts hidden above screen ════════════════════ */
    s_drawer = lv_obj_create(screen);
    lv_obj_set_size(s_drawer, W, DRAWER_H);
    lv_obj_set_pos(s_drawer, 0, DRAWER_CLOSED);  /* hidden */
    lv_obj_set_style_bg_color(s_drawer, C_DRAWER_BG, 0);
    lv_obj_set_style_bg_opa(s_drawer, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_drawer, 0, 0);
    lv_obj_set_style_border_width(s_drawer, 0, 0);
    lv_obj_set_style_border_side(s_drawer, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_color(s_drawer, C_GOLD, 0);
    lv_obj_set_style_border_width(s_drawer, 1, 0);
    lv_obj_set_style_pad_all(s_drawer, 12, 0);
    lv_obj_set_scrollbar_mode(s_drawer, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_drawer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_drawer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_drawer, drw_cb, LV_EVENT_PRESSED,  NULL);
    lv_obj_add_event_cb(s_drawer, drw_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_drawer, drw_cb, LV_EVENT_RELEASED, NULL);

    /* Drawer header row */
    s_drw_time = make_label(s_drawer, "00:00", C_GOLD, &lv_font_montserrat_14);
    lv_obj_set_pos(s_drw_time, 0, 0);

    s_drw_date = make_label(s_drawer, "-- --- ----", C_WHITE, &lv_font_montserrat_14);
    lv_obj_align_to(s_drw_date, s_drw_time, LV_ALIGN_OUT_RIGHT_MID, 12, 0);

    /* Close button */
    lv_obj_t *xbtn = make_label(s_drawer, LV_SYMBOL_CLOSE, C_MUTED, &lv_font_montserrat_14);
    lv_obj_set_pos(xbtn, W - 36, 0);
    lv_obj_add_flag(xbtn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(xbtn, close_cb, LV_EVENT_CLICKED, NULL);

    s_drw_wifi = make_label(s_drawer, LV_SYMBOL_WIFI " --", C_MUTED, &lv_font_montserrat_14);
    lv_obj_set_pos(s_drw_wifi, W - 160, 0);

    /* Divider */
    lv_obj_t *div = lv_obj_create(s_drawer);
    lv_obj_set_size(div, W - 24, 1);
    lv_obj_set_pos(div, 0, 24);
    lv_obj_set_style_bg_color(div, C_BORDER, 0);
    lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(div, 0, 0);
    lv_obj_set_style_radius(div, 0, 0);
    lv_obj_set_style_pad_all(div, 0, 0);

    /* "Upcoming Events" title */
    lv_obj_t *ev_hdr = make_label(s_drawer, "Upcoming Events",
                                   C_WHITE, &lv_font_montserrat_14);
    lv_obj_set_pos(ev_hdr, 0, 30);

    /* Event list container */
    s_drw_list = lv_obj_create(s_drawer);
    lv_obj_set_size(s_drw_list, W - 24, DRAWER_H - 70);
    lv_obj_set_pos(s_drw_list, 0, 50);
    lv_obj_set_style_bg_opa(s_drw_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_drw_list, 0, 0);
    lv_obj_set_style_radius(s_drw_list, 0, 0);
    lv_obj_set_style_pad_all(s_drw_list, 0, 0);
    lv_obj_set_scrollbar_mode(s_drw_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_layout(s_drw_list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_drw_list, LV_FLEX_FLOW_COLUMN);

    /* Swipe-up hint */
    lv_obj_t *sh = make_label(s_drawer, LV_SYMBOL_UP "  Swipe up to close",
                               C_MUTED, &lv_font_montserrat_14);
    lv_obj_set_pos(sh, 0, DRAWER_H - 36);

    /* Drawer must render above calendar but below modal overlays */
    lv_obj_move_foreground(s_drawer);
    lv_obj_move_foreground(s_bar);
}

void notif_bar_update(void)
{
    struct tm t = {0};
    ntp_get_local_time(&t);

    /* Bar: time */
    static char tbuf[10];
    snprintf(tbuf, sizeof(tbuf), "%02d:%02d", t.tm_hour, t.tm_min);
    if (s_bar_time) lv_label_set_text(s_bar_time, tbuf);

    /* Bar: WiFi dot colour */
    bool conn = wifi_is_connected();
    if (s_bar_wifi)
        lv_obj_set_style_text_color(s_bar_wifi, conn ? C_GREEN : C_RED, 0);

    /* Drawer: time + date + wifi */
    if (s_drw_time) lv_label_set_text(s_drw_time, tbuf);
    if (s_drw_date) {
        static char dbuf[32];
        static const char *MNAMES[]={"Jan","Feb","Mar","Apr","May","Jun",
                                     "Jul","Aug","Sep","Oct","Nov","Dec"};
        snprintf(dbuf, sizeof(dbuf), "%02d %s %04d",
                 t.tm_mday, MNAMES[t.tm_mon], t.tm_year+1900);
        lv_label_set_text(s_drw_date, dbuf);
    }
    if (s_drw_wifi) {
        static char wbuf[48];
        if (conn)
            snprintf(wbuf, sizeof(wbuf), LV_SYMBOL_WIFI "  %s", wifi_get_ssid());
        else
            snprintf(wbuf, sizeof(wbuf), LV_SYMBOL_WIFI "  offline");
        lv_label_set_text(s_drw_wifi, wbuf);
        lv_obj_set_style_text_color(s_drw_wifi, conn ? C_GREEN : C_RED, 0);
    }
}
