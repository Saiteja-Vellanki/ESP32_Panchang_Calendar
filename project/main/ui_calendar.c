/*
 * ui_calendar.c — SinebyCos Calendar UI v1.4
 *
 * Layout (480×480 round display, safe area ~440×440):
 *   y=0   : notif bar 24px
 *   y=24  : month header 44px  "‹  March 2026  ›   HH:MM"
 *   y=68  : day-name row 22px
 *   y=90  : gold separator 1px
 *   y=92  : calendar grid 6×64px = 384px
 *   y=476 : end (4px margin)
 *
 * Touch:
 *   Tap date   → panchang popup (today fetches on-demand, others show date)
 *   Swipe L/R  → prev/next month
 *   Long press → app menu
 */
#include "ui_calendar.h"
#include "panchang_data.h"
#include "panchang_fetcher.h"
#include "ntp_sync.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Declare fonts used in this file */

/* Registered by main.c — called when date is tapped */
static panchang_open_fn_t s_panchang_cb = NULL;
void ui_calendar_set_panchang_cb(panchang_open_fn_t cb) { s_panchang_cb = cb; }

/* Animation wrappers — lv_anim_exec_xcb_t expects (void*, int32_t).
 * lv_obj_set_style_opa takes 3 args, lv_obj_set_y takes lv_coord_t.
 * These thin wrappers match the expected signature exactly. */
static void anim_opa_cb(void *obj, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}
static void anim_y_cb(void *obj, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)obj, (lv_coord_t)v);
}
#include <stdlib.h>
#include "esp_log.h"

/* ── Design ──────────────────────────────────────────────────── */
#define C_BG          lv_color_make(  8, 10, 22)
#define C_HDR_BG      lv_color_make( 10, 13, 30)
#define C_CELL_BG     lv_color_make( 14, 18, 40)
#define C_CELL_ODD    lv_color_make( 17, 22, 48)
#define C_GOLD        lv_color_make(255,200, 55)
#define C_GOLD_DIM    lv_color_make(100, 78, 22)
#define C_TEXT        lv_color_make(210,216,235)
#define C_MUTED       lv_color_make( 75, 82,108)
#define C_SUN         lv_color_make(235, 75, 75)
#define C_SAT         lv_color_make( 75,155,240)
#define C_TODAY_BG    lv_color_make(255,200, 55)
#define C_TODAY_FG    lv_color_make(  8, 10, 22)
#define C_SEL_BG      lv_color_make( 25, 55,135)
#define C_SEL_FG      lv_color_make(255,255,255)
#define C_OVERLAY     lv_color_make(  0,  0,  0)
#define C_CARD_BG     lv_color_make( 11, 14, 34)
#define C_CARD_BORDER lv_color_make( 42, 50,100)
#define C_ROW_ALT     lv_color_make( 15, 20, 46)
#define C_LBL         lv_color_make(120,148,195)
#define C_VAL         lv_color_make(215,225,255)

/* ── Layout — centred safe grid for 480×480 round display ─────── */
#define SW      480
#define SH      480
#define BAR_H    24
#define HDR_Y    24
#define HDR_H    44
#define DN_Y     69
#define DN_H     22
#define LINE_Y   91
#define GRID_Y   93
#define ROWS      6
#define COLS      7
#define COL_W    56                      /* column pitch — fits 7 cols in circle */
#define GRID_X   ((SW - COLS*COL_W)/2)  /* =44, centred horizontally */
#define ROW_H    60                      /* row pitch               */
#define CELL_W   54                      /* cell width (2px gap)    */
#define CELL_H   58                      /* cell height (2px gap)   */

/* Panchang card overlay */
#define CARD_W  400
#define CARD_H  330
#define CARD_X  ((SW-CARD_W)/2)
#define CARD_Y  ((SH-CARD_H)/2)

/* Font for all calendar text — 16px for better readability */
#define CAL_FONT  lv_font_montserrat_14

#define MIN_YEAR 2025
#define MAX_YEAR 2099

/* ── Strings ─────────────────────────────────────────────────── */
static const char *ENG_DAYS[]   = {"S","M","T","W","T","F","S"};
static const char *ENG_DAYS_FULL[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
static const char *ENG_MONTHS[] = {
    "January","February","March","April","May","June",
    "July","August","September","October","November","December"
};

/* ── State ───────────────────────────────────────────────────── */
static int  s_vy, s_vm, s_sel_d;
static int  s_ty, s_tm, s_td;
static int  s_swipe_x = -1;
static bool s_swiped  = false;
static bool s_modal_open = false;
static bool s_active  = false;  /* true only while calendar is on screen */

/* ── Widgets ─────────────────────────────────────────────────── */
static lv_obj_t *s_lbl_month  = NULL;
static lv_obj_t *s_lbl_time   = NULL;
static lv_obj_t *s_cells[42];
static lv_obj_t *s_overlay    = NULL;
static lv_obj_t *s_card       = NULL;
static lv_obj_t *s_card_title = NULL;
static lv_obj_t *s_card_body  = NULL;

/* ── Helpers ─────────────────────────────────────────────────── */
static int days_in_month(int y, int m)
{
    static const int d[]={0,31,28,31,30,31,30,31,31,30,31,30,31};
    if (m==2 && ((y%4==0&&y%100!=0)||y%400==0)) return 29;
    return d[m];
}
static int first_dow(int y, int m)
{
    struct tm t={0}; t.tm_year=y-1900; t.tm_mon=m-1; t.tm_mday=1;
    mktime(&t); return t.tm_wday;
}
static lv_obj_t *mlbl(lv_obj_t *p, const char *txt, lv_color_t c, const lv_font_t *f)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
    return l;
}

/* ── Panchang card ───────────────────────────────────────────── */
static void card_close(void);

static void card_open(int day)
{
    bool today = (s_vy==s_ty && s_vm==s_tm && day==s_td);
    int  dow   = (first_dow(s_vy,s_vm)+day-1)%7;

    /* Title: "15 March 2026  —  Sunday" */
    static char title[64];
    snprintf(title, sizeof(title), "%d %s %d  —  %s",
             day, ENG_MONTHS[s_vm-1], s_vy, ENG_DAYS_FULL[dow]);
    lv_label_set_text(s_card_title, title);

    lv_obj_clean(s_card_body);

    typedef struct { const char *lbl; const char *val; } Row;
    Row rows[12]; int nr=0;

    if (today && g_panchang.data_valid) {
        if (g_panchang.thithi[0])
            rows[nr++]=(Row){"Thithi",    g_panchang.thithi};
        if (g_panchang.nakshatra[0])
            rows[nr++]=(Row){"Nakshatra", g_panchang.nakshatra};
        if (g_panchang.yoga[0])
            rows[nr++]=(Row){"Yoga",      g_panchang.yoga};
        if (g_panchang.vara[0])
            rows[nr++]=(Row){"Vara",      g_panchang.vara};
        if (g_panchang.masa[0])
            rows[nr++]=(Row){"Masa",      g_panchang.masa};
        if (g_panchang.samvatsara[0])
            rows[nr++]=(Row){"Samvat",    g_panchang.samvatsara};
        if (g_panchang.sunrise[0])
            rows[nr++]=(Row){"Sunrise",   g_panchang.sunrise};
        if (g_panchang.sunset[0])
            rows[nr++]=(Row){"Sunset",    g_panchang.sunset};
        if (g_panchang.rahu_kalam[0])
            rows[nr++]=(Row){"Rahu Kal.", g_panchang.rahu_kalam};
    } else if (today && g_panchang.fetching) {
        lv_obj_t *l = mlbl(s_card_body,"Fetching panchang data...",
                           C_MUTED, &CAL_FONT);
        lv_obj_set_width(l, CARD_W-32);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    } else if (today && !g_panchang.data_valid) {
        lv_obj_t *l = mlbl(s_card_body,"Panchang unavailable.\nCheck WiFi connection.",
                           C_MUTED, &CAL_FONT);
        lv_obj_set_width(l, CARD_W-32);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    } else {
        /* Non-today date — show day info */
        static char info[64];
        snprintf(info, sizeof(info), "%s, %d %s %d",
                 ENG_DAYS_FULL[dow], day, ENG_MONTHS[s_vm-1], s_vy);
        lv_obj_t *l = mlbl(s_card_body, info, C_TEXT, &CAL_FONT);
        lv_obj_set_width(l, CARD_W-32);
        lv_obj_t *l2 = mlbl(s_card_body,"Panchang data available\nfor today only.",
                            C_MUTED, &CAL_FONT);
        lv_obj_set_width(l2, CARD_W-32);
        lv_label_set_long_mode(l2, LV_LABEL_LONG_WRAP);
    }

    /* Data rows */
    lv_color_t row_colors[2] = {C_CARD_BG, C_ROW_ALT};
    for (int i=0; i<nr; i++) {
        lv_obj_t *row = lv_obj_create(s_card_body);
        lv_obj_set_size(row, CARD_W-32, 28);
        lv_obj_set_style_bg_color(row, row_colors[i%2], 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_outline_width(row, 0, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_pad_hor(row, 8, 0);
        lv_obj_set_style_pad_ver(row, 0, 0);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *ll = mlbl(row, rows[i].lbl, C_LBL, &CAL_FONT);
        lv_obj_align(ll, LV_ALIGN_LEFT_MID, 0, 0);

        lv_obj_t *lv2 = mlbl(row, rows[i].val, C_VAL, &CAL_FONT);
        lv_obj_align(lv2, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_set_width(lv2, (CARD_W-32)*6/10);
        lv_label_set_long_mode(lv2, LV_LABEL_LONG_DOT);
    }

    s_modal_open = true;
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_card, LV_OBJ_FLAG_HIDDEN); /* show card for modal */
    lv_obj_set_style_opa(s_overlay, LV_OPA_TRANSP, 0);
    lv_obj_move_foreground(s_overlay);
    lv_obj_move_foreground(s_card);

    /* Fade in overlay */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_overlay);
    lv_anim_set_values(&a, LV_OPA_TRANSP, 160);
    lv_anim_set_time(&a, 180);
    lv_anim_set_exec_cb(&a, anim_opa_cb);
    lv_anim_start(&a);

    /* Slide card in from bottom */
    lv_obj_set_pos(s_card, CARD_X, CARD_Y+24);
    lv_obj_set_style_opa(s_card, LV_OPA_TRANSP, 0);
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_card);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_time(&a, 200);
    lv_anim_set_exec_cb(&a, anim_opa_cb);
    lv_anim_start(&a);
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_card);
    lv_anim_set_values(&a, CARD_Y+24, CARD_Y);
    lv_anim_set_time(&a, 200);
    lv_anim_set_exec_cb(&a, anim_y_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void card_close(void)
{
    if (!s_modal_open) return;
    s_modal_open = false;
    lv_obj_clear_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN); /* hide card after modal closes */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_overlay);
    lv_anim_set_values(&a, 160, LV_OPA_TRANSP);
    lv_anim_set_time(&a, 140);
    lv_anim_set_exec_cb(&a, anim_opa_cb);
    lv_anim_start(&a);
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_card);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
    lv_anim_set_time(&a, 140);
    lv_anim_set_exec_cb(&a, anim_opa_cb);
    lv_anim_start(&a);
}

/* ── Render month ────────────────────────────────────────────── */
static void render_month(void)
{
    if (!s_active) return;  /* bail if calendar was torn down — prevents crash on freed cells */
    static char hdr[48];
    snprintf(hdr, sizeof(hdr), "\xe2\x80\xb9  %s %d  \xe2\x80\xba",
             ENG_MONTHS[s_vm-1], s_vy);
    lv_label_set_text(s_lbl_month, hdr);

    int fdow = first_dow(s_vy,s_vm);
    int dim  = days_in_month(s_vy,s_vm);

    for (int i=0; i<42; i++) {
        int day = i-fdow+1;
        lv_obj_t *cell = s_cells[i];
        lv_obj_t *nl   = lv_obj_get_child(cell, 0);

        if (day<1 || day>dim) {
            lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
            lv_label_set_text(nl, "");
            lv_obj_clear_flag(cell, LV_OBJ_FLAG_CLICKABLE);
            continue;
        }
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        bool today = (s_vy==s_ty && s_vm==s_tm && day==s_td);
        bool sel   = (!today && day==s_sel_d);
        int  dow   = i%7;
        int  wk    = i/7;

        lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(cell,
            today ? C_TODAY_BG :
            sel   ? C_SEL_BG  :
            wk%2==0 ? C_CELL_BG : C_CELL_ODD, 0);
        lv_obj_set_style_border_width(cell, today||sel ? 2 : 0, 0);
        lv_obj_set_style_border_color(cell, today?C_GOLD:C_SEL_BG, 0);

        static char dn[4];
        int d2 = (day>0&&day<=31)?day:0;
        snprintf(dn, sizeof(dn), "%d", d2);
        lv_label_set_text(nl, dn);
        lv_obj_set_style_text_color(nl,
            today ? C_TODAY_FG :
            sel   ? C_SEL_FG  :
            dow==0? C_SUN     :
            dow==6? C_SAT     : C_TEXT, 0);
        lv_obj_set_style_text_font(nl, &CAL_FONT, 0);
    }
}

/* ── Callbacks ───────────────────────────────────────────────── */
static void cell_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_SHORT_CLICKED) return;
    lv_obj_t *cell = lv_event_get_target(e);
    lv_obj_t *nl   = lv_obj_get_child(cell, 0);
    const char *t  = lv_label_get_text(nl);
    if (!t||!t[0]) return;
    int d = atoi(t);
    if (d<1) return;
    s_sel_d = d;
    ESP_LOGI("Touch", "cell CLICKED day=%d pos=(%d,%d)", d,
             lv_obj_get_x(cell), lv_obj_get_y(cell));
    /* Fetch panchang on-demand when today is tapped */
    if (s_vy==s_ty && s_vm==s_tm && d==s_td && !g_panchang.data_valid && !g_panchang.fetching)
        panchang_fetch_async();
    /* Open panchang page immediately — skip render_month() to avoid delay */
    if (s_panchang_cb) {
        int dow = (first_dow(s_vy,s_vm)+d-1)%7;
        s_panchang_cb(d, s_vm, s_vy, dow);
    }
}

static void overlay_cb(lv_event_t *e)
{
    if (lv_event_get_code(e)==LV_EVENT_CLICKED) card_close();
}

static void screen_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (s_modal_open) { if(code==LV_EVENT_PRESSED||code==LV_EVENT_RELEASED) card_close(); return; }
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t p; lv_indev_get_point(indev, &p);
    if (code==LV_EVENT_PRESSED) {
        s_swipe_x=p.x; s_swiped=false;
    } else if (code==LV_EVENT_PRESSING) {
        if (s_swipe_x<0) return;
        int dx=p.x-s_swipe_x;
        /* ONLY handle LEFT swipe (dx < -45) for month change.
         * Right swipe (dx > 0) is handled by cb_swipe_back — DO NOT touch here.
         * Mixing both in same event causes render_month on freed cells → crash. */
        if (!s_swiped && dx < -35) {
            s_swiped=true; s_swipe_x=-1;
            s_vm += 1;
            if (s_vm>12){s_vm=1;s_vy++;}
            if (s_vy>MAX_YEAR){s_vy=MAX_YEAR;s_vm=12;}
            if (s_sel_d>days_in_month(s_vy,s_vm)) s_sel_d=1;
            render_month();
        }
    } else { s_swipe_x=-1; s_swiped=false; }
}

static void hdr_cb(lv_event_t *e)
{
    if (s_modal_open) return;
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_point_t p; lv_indev_get_point(indev, &p);
    int delta=(p.x<SW/2)?-1:+1;
    s_vm+=delta;
    if (s_vm>12){s_vm=1;s_vy++;}
    if (s_vm<1) {s_vm=12;s_vy--;}
    if (s_vy<MIN_YEAR){s_vy=MIN_YEAR;s_vm=1;}
    if (s_vy>MAX_YEAR){s_vy=MAX_YEAR;s_vm=12;}
    if (s_sel_d>days_in_month(s_vy,s_vm)) s_sel_d=1;
    render_month();
}

static void long_press_cb(lv_event_t *e)
{
    if (lv_event_get_code(e)==LV_EVENT_LONG_PRESSED) app_open_menu();
}

/* ── Init ────────────────────────────────────────────────────── */
void ui_calendar_init(lv_obj_t *screen)
{
    s_active = true;  /* calendar is now live — render_month may run */
    struct tm t={0};
    ntp_get_local_time(&t);
    s_ty=t.tm_year+1900;
    if (s_ty<MIN_YEAR){s_ty=2026;s_tm=3;s_td=1;}
    else {s_tm=t.tm_mon+1;s_td=t.tm_mday;}
    if (s_ty>MAX_YEAR) s_ty=MAX_YEAR;
    s_vy=s_ty; s_vm=s_tm; s_sel_d=s_td;

    lv_obj_set_style_bg_color(screen, C_BG, 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(screen, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(screen, true, 0);
    lv_obj_set_scrollbar_mode(screen, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(screen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(screen, screen_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(screen, screen_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(screen, screen_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(screen, long_press_cb, LV_EVENT_LONG_PRESSED, NULL);

    /* Header */
    lv_obj_t *hdr = lv_obj_create(screen);
    lv_obj_set_size(hdr, SW, HDR_H);
    lv_obj_set_pos(hdr, 0, HDR_Y);
    lv_obj_set_style_bg_color(hdr, C_HDR_BG, 0);
    lv_obj_set_style_bg_opa(hdr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(hdr, 0, 0);
    lv_obj_set_style_outline_width(hdr, 0, 0);
    lv_obj_set_style_radius(hdr, 0, 0);
    lv_obj_set_style_pad_all(hdr, 0, 0);
    lv_obj_set_scrollbar_mode(hdr, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hdr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(hdr, hdr_cb, LV_EVENT_CLICKED, NULL);

    s_lbl_month = mlbl(hdr,"",C_GOLD,&CAL_FONT);
    lv_obj_align(s_lbl_month, LV_ALIGN_CENTER, -20, 0);

    s_lbl_time = mlbl(hdr,"",C_MUTED,&CAL_FONT);
    lv_obj_align(s_lbl_time, LV_ALIGN_RIGHT_MID, -10, 0);

    /* Day name row */
    for (int d=0;d<COLS;d++) {
        lv_obj_t *l = mlbl(screen, ENG_DAYS[d],
            d==0?C_SUN:d==6?C_SAT:C_GOLD_DIM, &CAL_FONT);
        lv_obj_set_size(l, COL_W, DN_H);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(l, GRID_X+d*COL_W, DN_Y);
    }

    /* Separator */
    lv_obj_t *sep = lv_obj_create(screen);
    lv_obj_set_size(sep, SW, 1);
    lv_obj_set_pos(sep, 0, LINE_Y);
    lv_obj_set_style_bg_color(sep, C_GOLD_DIM, 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sep, 0, 0);
    lv_obj_set_style_outline_width(sep, 0, 0);
    lv_obj_set_style_radius(sep, 0, 0);
    lv_obj_set_style_pad_all(sep, 0, 0);

    /* Day cells */
    for (int i=0; i<42; i++) {
        int col=i%7, row=i/7;
        /* Check if cell centre is outside r=240 (hardware display edge) */
        int x_mid = GRID_X + col*COL_W + CELL_W/2;
        int y_mid = GRID_Y + row*ROW_H + CELL_H/2;
        int dx = x_mid-240, dy = y_mid-240;
        bool corner_cell = (dx*dx + dy*dy) > (238*238);

        lv_obj_t *cell = lv_obj_create(screen);
        lv_obj_set_size(cell, CELL_W, CELL_H);
        lv_obj_set_pos(cell, GRID_X+col*COL_W+1, GRID_Y+row*ROW_H+1);
        lv_obj_set_style_bg_color(cell, C_CELL_BG, 0);
        /* Corner cells get transparent bg so circle clips cleanly */
        lv_obj_set_style_bg_opa(cell, corner_cell ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(cell, 0, 0);
        lv_obj_set_style_outline_width(cell, 0, 0);
        lv_obj_set_style_radius(cell, 6, 0);
        lv_obj_set_style_pad_all(cell, 0, 0);
        lv_obj_set_style_shadow_width(cell, 0, 0);
        lv_obj_set_scrollbar_mode(cell, LV_SCROLLBAR_MODE_OFF);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(cell, cell_cb, LV_EVENT_SHORT_CLICKED, NULL);
        lv_obj_t *nl = mlbl(cell,"", corner_cell ? C_MUTED : C_TEXT, &CAL_FONT);
        lv_obj_align(nl, LV_ALIGN_CENTER, 0, 0);
        s_cells[i]=cell;
    }

    /* Dim overlay — ONLY clickable when modal is open */
    s_overlay = lv_obj_create(screen);
    lv_obj_set_size(s_overlay, SW, SH);
    lv_obj_set_pos(s_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_overlay, C_OVERLAY, 0);
    lv_obj_set_style_bg_opa(s_overlay, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_overlay, 0, 0);
    lv_obj_set_style_outline_width(s_overlay, 0, 0);
    lv_obj_set_style_radius(s_overlay, 0, 0);
    lv_obj_set_style_pad_all(s_overlay, 0, 0);
    lv_obj_set_scrollbar_mode(s_overlay, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN); /* hidden = no hit test */
    lv_obj_add_event_cb(s_overlay, overlay_cb, LV_EVENT_CLICKED, NULL);

    /* Panchang card — centred, safe inside round display */
    s_card = lv_obj_create(screen);
    lv_obj_set_size(s_card, CARD_W, CARD_H);
    lv_obj_set_pos(s_card, CARD_X, CARD_Y);
    lv_obj_set_style_bg_color(s_card, C_CARD_BG, 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_card, C_CARD_BORDER, 0);
    lv_obj_set_style_border_width(s_card, 1, 0);
    lv_obj_set_style_outline_width(s_card, 0, 0);
    lv_obj_set_style_radius(s_card, 16, 0);
    lv_obj_set_style_pad_all(s_card, 16, 0);
    lv_obj_set_style_opa(s_card, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_card, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN); /* hidden until modal opens */

    /* Drag handle indicator */
    lv_obj_t *hdl = lv_obj_create(s_card);
    lv_obj_set_size(hdl, 40, 4);
    lv_obj_align(hdl, LV_ALIGN_TOP_MID, 0, -8);
    lv_obj_set_style_bg_color(hdl, C_CARD_BORDER, 0);
    lv_obj_set_style_bg_opa(hdl, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(hdl, 0, 0);
    lv_obj_set_style_outline_width(hdl, 0, 0);
    lv_obj_set_style_radius(hdl, 2, 0);
    lv_obj_set_style_pad_all(hdl, 0, 0);
    lv_obj_set_scrollbar_mode(hdl, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(hdl, LV_OBJ_FLAG_SCROLLABLE);

    /* Title */
    s_card_title = mlbl(s_card,"",C_GOLD,&CAL_FONT);
    lv_obj_align(s_card_title, LV_ALIGN_TOP_LEFT, 0, 4);
    lv_obj_set_width(s_card_title, CARD_W-32);
    lv_label_set_long_mode(s_card_title, LV_LABEL_LONG_WRAP);

    /* Divider */
    lv_obj_t *cdiv = lv_obj_create(s_card);
    lv_obj_set_size(cdiv, CARD_W-32, 1);
    lv_obj_align(cdiv, LV_ALIGN_TOP_LEFT, 0, 28);
    lv_obj_set_style_bg_color(cdiv, C_CARD_BORDER, 0);
    lv_obj_set_style_bg_opa(cdiv, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cdiv, 0, 0);
    lv_obj_set_style_outline_width(cdiv, 0, 0);
    lv_obj_set_style_radius(cdiv, 0, 0);
    lv_obj_set_style_pad_all(cdiv, 0, 0);
    lv_obj_set_scrollbar_mode(cdiv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(cdiv, LV_OBJ_FLAG_SCROLLABLE);

    /* Close hint at bottom */
    lv_obj_t *hint = mlbl(s_card, "Tap outside to close", C_MUTED, &CAL_FONT);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);

    /* Card body — rows go here */
    s_card_body = lv_obj_create(s_card);
    lv_obj_set_size(s_card_body, CARD_W-32, CARD_H-72);
    lv_obj_align(s_card_body, LV_ALIGN_TOP_LEFT, 0, 34);
    lv_obj_set_style_bg_opa(s_card_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_card_body, 0, 0);
    lv_obj_set_style_outline_width(s_card_body, 0, 0);
    lv_obj_set_style_radius(s_card_body, 0, 0);
    lv_obj_set_style_pad_all(s_card_body, 0, 0);
    lv_obj_set_scrollbar_mode(s_card_body, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_layout(s_card_body, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_card_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_card_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(s_card_body, 2, 0);

    render_month();
}

/* ── Update (called every second) ───────────────────────────── */
void ui_calendar_deactivate(void) { s_active = false; s_modal_open = false; }

void ui_calendar_update(void)
{
    struct tm t={0};
    ntp_get_local_time(&t);

    static char tbuf[10];
    snprintf(tbuf, sizeof(tbuf), "%02d:%02d", t.tm_hour, t.tm_min);
    if (s_lbl_time) lv_label_set_text(s_lbl_time, tbuf);

    int ny=t.tm_year+1900, nm=t.tm_mon+1, nd=t.tm_mday;
    if (ny!=s_ty||nm!=s_tm||nd!=s_td) {
        s_ty=ny; s_tm=nm; s_td=nd;
        render_month();
    }

    /* Refresh card if open and panchang just arrived */
    if (s_modal_open && g_panchang.data_valid)
        card_open(s_sel_d);
}
