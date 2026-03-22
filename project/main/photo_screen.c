/*
 * photo_screen.c
 * Shows owner photo (circular, pre-masked) for 30s with countdown,
 * then calls on_done() to proceed to calendar.
 * Uses pre-converted LVGL RGB565 image — no runtime JPEG decode needed.
 */
#include "photo_screen.h"
#include "photo_img.h"
#include "esp_log.h"
#include "lvgl.h"
#include <stdio.h>

static const char *TAG = "Photo";

#define COUNTDOWN_S  30

static bool    s_active   = false;
static int     s_ticks    = 0;
static void  (*s_on_done)(void) = NULL;
static lv_obj_t *s_lbl_cnt = NULL;

void photo_screen_show(lv_obj_t *scr, void (*on_done)(void))
{
    s_on_done = on_done;
    s_ticks   = 0;
    s_active  = true;
    s_lbl_cnt = NULL;

    /* Dark background */
    lv_obj_set_style_bg_color(scr, lv_color_make(5, 5, 15), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Image — circular mask is pre-baked into the pixel data */
    lv_obj_t *img = lv_img_create(scr);
    lv_img_set_src(img, &photo_img_dsc);
    lv_obj_set_pos(img, 0, 0);

    /* Gold border ring drawn as a thin circle object on top */
    lv_obj_t *ring = lv_obj_create(scr);
    lv_obj_set_size(ring, 476, 476);
    lv_obj_align(ring, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(ring, lv_color_make(255, 200, 55), 0);
    lv_obj_set_style_border_width(ring, 4, 0);
    lv_obj_set_style_border_opa(ring, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(ring, 0, 0);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);

    /* Countdown pill at the bottom */
    s_lbl_cnt = lv_label_create(scr);
    lv_obj_set_style_text_color(s_lbl_cnt, lv_color_make(255, 255, 255), 0);
    lv_obj_set_style_text_font(s_lbl_cnt, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(s_lbl_cnt, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(s_lbl_cnt, lv_color_make(0, 0, 0), 0);
    lv_obj_set_style_bg_opa(s_lbl_cnt, 140, 0);
    lv_obj_set_style_radius(s_lbl_cnt, 14, 0);
    lv_obj_set_style_pad_hor(s_lbl_cnt, 18, 0);
    lv_obj_set_style_pad_ver(s_lbl_cnt, 7, 0);
    lv_label_set_text_fmt(s_lbl_cnt, "Calendar opens in %d s", COUNTDOWN_S);
    lv_obj_align(s_lbl_cnt, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_move_foreground(s_lbl_cnt);

    ESP_LOGI(TAG, "Photo screen active");
}

void photo_screen_tick(void)
{
    if (!s_active) return;
    s_ticks++;
    int remaining = COUNTDOWN_S - s_ticks;
    if (s_lbl_cnt && remaining > 0)
        lv_label_set_text_fmt(s_lbl_cnt, "Calendar opens in %d s", remaining);
    if (s_ticks >= COUNTDOWN_S) {
        s_active = false;
        ESP_LOGI(TAG, "Photo countdown done");
        if (s_on_done) s_on_done();
    }
}

bool photo_screen_active(void) { return s_active; }
