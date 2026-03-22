/*
 * display_driver.c – LilyGo T-RGB 2.8" ST7701S 480×480
 *
 * WDT ROOT CAUSE (final answer):
 *   LVGL_TICK_PERIOD_MS was 2ms → LVGL thought it ran at 500fps.
 *   lv_timer_handler() returned delay=0 every call.
 *   The LVGL task looped at full CPU speed → IDLE(0) never ran → WDT.
 *   Fix: LVGL_TICK_PERIOD_MS=10, task priority=1, min yield=10ms.
 *
 * FLICKER ROOT CAUSE (final answer):
 *   draw_bitmap() with bounce buffer IS non-blocking (DMA).
 *   Flicker was from LVGL re-rendering every tick due to dirty marks
 *   caused by lv_label_set_text every second in ui_update_task.
 *   Fix: only call set_text when content actually changes (see ui_calendar.c).
 */
#include "display_driver.h"
#include "config.h"
#include "xl9535.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/i2c.h"
/* esp_lcd headers — component 'esp_lcd' must be in REQUIRES in CMakeLists */
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "lvgl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include <string.h>
#include "touch_gt911.h"

static const char *TAG = "Display";
static lv_disp_t             *s_disp  = NULL;
static esp_lcd_panel_handle_t s_panel = NULL;
static SemaphoreHandle_t s_lvgl_mux   = NULL;

/* Forward declarations */
static void touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *d);

/* ── ST7701S init (exact from LilyGo official) ───────────────── */
typedef struct { uint8_t cmd; uint8_t data[16]; uint8_t len; } lcd_cmd_t;
DRAM_ATTR static const lcd_cmd_t s_cmds[] = {
    {0xFF,{0x77,0x01,0x00,0x00,0x10},5},{0xC0,{0x3b,0x00},2},
    {0xC1,{0x0b,0x02},2},{0xC2,{0x07,0x02},2},{0xCC,{0x10},1},{0xCD,{0x08},1},
    {0xb0,{0x00,0x11,0x16,0x0e,0x11,0x06,0x05,0x09,0x08,0x21,0x06,0x13,0x10,0x29,0x31,0x18},16},
    {0xb1,{0x00,0x11,0x16,0x0e,0x11,0x07,0x05,0x09,0x09,0x21,0x05,0x13,0x11,0x2a,0x31,0x18},16},
    {0xFF,{0x77,0x01,0x00,0x00,0x11},5},{0xb0,{0x6d},1},{0xb1,{0x37},1},
    {0xb2,{0x81},1},{0xb3,{0x80},1},{0xb5,{0x43},1},{0xb7,{0x85},1},
    {0xb8,{0x20},1},{0xc1,{0x78},1},{0xc2,{0x78},1},{0xc3,{0x8c},1},
    {0xd0,{0x88},1},{0xe0,{0x00,0x00,0x02},3},
    {0xe1,{0x03,0xa0,0x00,0x00,0x04,0xa0,0x00,0x00,0x00,0x20,0x20},11},
    {0xe2,{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},13},
    {0xe3,{0x00,0x00,0x11,0x00},4},{0xe4,{0x22,0x00},2},
    {0xe5,{0x05,0xec,0xa0,0xa0,0x07,0xee,0xa0,0xa0,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},16},
    {0xe6,{0x00,0x00,0x11,0x00},4},{0xe7,{0x22,0x00},2},
    {0xe8,{0x06,0xed,0xa0,0xa0,0x08,0xef,0xa0,0xa0,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},16},
    {0xeb,{0x00,0x00,0x40,0x40,0x00,0x00,0x00},7},
    {0xed,{0xff,0xff,0xff,0xba,0x0a,0xbf,0x45,0xff,0xff,0x54,0xfb,0xa0,0xab,0xff,0xff,0xff},16},
    {0xef,{0x10,0x0d,0x04,0x08,0x3f,0x1f},6},
    {0xFF,{0x77,0x01,0x00,0x00,0x13},5},{0xef,{0x08},1},
    {0xFF,{0x77,0x01,0x00,0x00,0x00},5},{0x36,{0x08},1},{0x3a,{0x66},1},
    {0x11,{0},0x80},{0x29,{0},0x80},{0,{0},0xff}
};

/* ── XL9535 SPI ──────────────────────────────────────────────── */
static void spi_byte(uint8_t d) {
    for(int i=0;i<8;i++){
        xl9535_digitalWrite(LCD_SDA_PIN,(d&0x80)?1:0); d<<=1;
        xl9535_digitalWrite(LCD_CLK_PIN,0);
        xl9535_digitalWrite(LCD_CLK_PIN,1);
    }
}
static void spi_cmd(uint8_t c) {
    xl9535_digitalWrite(LCD_CS_PIN,0);
    xl9535_digitalWrite(LCD_SDA_PIN,0);
    xl9535_digitalWrite(LCD_CLK_PIN,0);
    xl9535_digitalWrite(LCD_CLK_PIN,1);
    spi_byte(c); xl9535_digitalWrite(LCD_CS_PIN,1);
}
static void spi_data(const uint8_t *d,int n) {
    for(int i=0;i<n;i++){
        xl9535_digitalWrite(LCD_CS_PIN,0);
        xl9535_digitalWrite(LCD_SDA_PIN,1);
        xl9535_digitalWrite(LCD_CLK_PIN,0);
        xl9535_digitalWrite(LCD_CLK_PIN,1);
        spi_byte(d[i]); xl9535_digitalWrite(LCD_CS_PIN,1);
    }
}
static void tft_init(void) {
    xl9535_pinMode(LCD_SDA_PIN,OUTPUT); xl9535_pinMode(LCD_CLK_PIN,OUTPUT);
    xl9535_pinMode(LCD_CS_PIN,OUTPUT);  xl9535_pinMode(LCD_RST_PIN,OUTPUT);
    xl9535_digitalWrite(LCD_SDA_PIN,1); xl9535_digitalWrite(LCD_CLK_PIN,1);
    xl9535_digitalWrite(LCD_CS_PIN,1);
    xl9535_digitalWrite(LCD_RST_PIN,1); vTaskDelay(pdMS_TO_TICKS(200));
    xl9535_digitalWrite(LCD_RST_PIN,0); vTaskDelay(pdMS_TO_TICKS(200));
    xl9535_digitalWrite(LCD_RST_PIN,1); vTaskDelay(pdMS_TO_TICKS(200));
    for(int i=0; s_cmds[i].len!=0xff; i++){
        spi_cmd(s_cmds[i].cmd);
        spi_data(s_cmds[i].data, s_cmds[i].len & 0x1F);
        if(s_cmds[i].len & 0x80) vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/* ── Flush callback ───────────────────────────────────────────── */
static volatile bool s_vsync_done = false;

static bool vsync_cb(esp_lcd_panel_handle_t panel,
                     const esp_lcd_rgb_panel_event_data_t *data, void *ctx)
{
    (void)panel; (void)data;
    /* Signal from ISR — task picks this up in flush_cb */
    BaseType_t xHigherPriority = pdFALSE;
    SemaphoreHandle_t sem = (SemaphoreHandle_t)ctx;
    xSemaphoreGiveFromISR(sem, &xHigherPriority);
    return xHigherPriority == pdTRUE;
}

static SemaphoreHandle_t s_vsync_sem = NULL;

static void flush_cb(lv_disp_drv_t *drv, const lv_area_t *area,
                     lv_color_t *map)
{
    esp_lcd_panel_draw_bitmap((esp_lcd_panel_handle_t)drv->user_data,
        area->x1, area->y1, area->x2+1, area->y2+1, map);
    /* Wait for vsync so we don't write to framebuffer while DMA is scanning it */
    if (s_vsync_sem) xSemaphoreTake(s_vsync_sem, pdMS_TO_TICKS(30));
    lv_disp_flush_ready(drv);
}

static void tick_cb(void *a) { lv_tick_inc(LVGL_TICK_PERIOD_MS); }

/* ── display_init ────────────────────────────────────────────── */
void display_init(void)
{
    /* I2C */
    i2c_config_t ic={.mode=I2C_MODE_MASTER,.sda_io_num=PIN_IIC_SDA,
        .scl_io_num=PIN_IIC_SCL,.sda_pullup_en=GPIO_PULLUP_ENABLE,
        .scl_pullup_en=GPIO_PULLUP_ENABLE,.master.clk_speed=400000};
    ESP_ERROR_CHECK(i2c_param_config(XL9535_I2C_NUM,&ic));
    ESP_ERROR_CHECK(i2c_driver_install(XL9535_I2C_NUM,I2C_MODE_MASTER,0,0,0));
    xl9535_begin(0,0,0,XL9535_I2C_NUM);

    /* Power */
    xl9535_pinMode(PWR_EN_PIN,OUTPUT);
    xl9535_digitalWrite(PWR_EN_PIN,1);
    vTaskDelay(pdMS_TO_TICKS(50));

    /* Touch reset */
    xl9535_pinMode(TP_RES_PIN,OUTPUT);
    xl9535_digitalWrite(TP_RES_PIN,1); vTaskDelay(pdMS_TO_TICKS(200));
    xl9535_digitalWrite(TP_RES_PIN,0); vTaskDelay(pdMS_TO_TICKS(200));
    xl9535_digitalWrite(TP_RES_PIN,1);

    /* ST7701S */
    tft_init();

    /* Backlight off */
    gpio_set_direction((gpio_num_t)PIN_LCD_BL,GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t)PIN_LCD_BL,0);

    /* RGB panel — bounce buffer for smooth PSRAM DMA */
    esp_lcd_rgb_panel_config_t pcfg={
        .clk_src=LCD_CLK_SRC_DEFAULT,
        .timings={
            .pclk_hz=LCD_PIXEL_CLOCK_HZ,
            .h_res=LCD_H_RES,.v_res=LCD_V_RES,
            .hsync_pulse_width=1,.hsync_back_porch=30,.hsync_front_porch=50,
            .vsync_pulse_width=1,.vsync_back_porch=30,.vsync_front_porch=20,
            .flags.pclk_active_neg=1,
        },
        .data_width=16,
        .bounce_buffer_size_px = LCD_H_RES * 20,
        .psram_trans_align=64,
        .hsync_gpio_num=PIN_LCD_HSYNC,.vsync_gpio_num=PIN_LCD_VSYNC,
        .de_gpio_num=PIN_LCD_DE,.pclk_gpio_num=PIN_LCD_PCLK,
        .disp_gpio_num=-1,
        .data_gpio_nums={
            PIN_LCD_D13,PIN_LCD_D14,PIN_LCD_D15,PIN_LCD_D16,PIN_LCD_D17,
            PIN_LCD_D6, PIN_LCD_D7, PIN_LCD_D8, PIN_LCD_D9, PIN_LCD_D10,PIN_LCD_D11,
            PIN_LCD_D1, PIN_LCD_D2, PIN_LCD_D3, PIN_LCD_D4, PIN_LCD_D5,
        },
        .flags.fb_in_psram=1,
    };
    ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&pcfg,&s_panel));
    s_vsync_sem = xSemaphoreCreateBinary();
    assert(s_vsync_sem);
    esp_lcd_rgb_panel_event_callbacks_t cbs = { .on_vsync = vsync_cb };
    ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(s_panel, &cbs, s_vsync_sem));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    gpio_set_level((gpio_num_t)PIN_LCD_BL,1);

    /* LVGL init */
    lv_init();

    /* LVGL draw buffers in INTERNAL SRAM — faster than PSRAM for CPU writes.
     * 20 lines × 480 × 2 bytes = 19.2KB each. Two buffers = 38.4KB total.
     * LVGL ping-pongs between them while DMA flushes the other.
     * full_refresh=0: only dirty regions redrawn → much less CPU work per frame. */
    static lv_color_t db1[LCD_H_RES * 20];
    static lv_color_t db2[LCD_H_RES * 20];
    static lv_disp_draw_buf_t dbuf;
    lv_disp_draw_buf_init(&dbuf, db1, db2, LCD_H_RES * 20);

    static lv_disp_drv_t ddrv;
    lv_disp_drv_init(&ddrv);
    ddrv.hor_res      = LCD_H_RES;
    ddrv.ver_res      = LCD_V_RES;
    ddrv.flush_cb     = flush_cb;
    ddrv.draw_buf     = &dbuf;
    ddrv.user_data    = s_panel;
    ddrv.full_refresh = 0;  /* partial redraw: only dirty regions, no tearing */
    s_disp = lv_disp_drv_register(&ddrv);

    /* Touch — 10ms poll for snappy response */
    touch_init();
    static lv_indev_drv_t idrv;
    lv_indev_drv_init(&idrv);
    idrv.type                 = LV_INDEV_TYPE_POINTER;
    idrv.read_cb              = touch_cb;
    idrv.long_press_time      = 400;
    idrv.long_press_repeat_time = 200;
    idrv.scroll_limit         = 10;  /* px before scroll mode — keep PRESSING alive */
    lv_indev_t *indev = lv_indev_drv_register(&idrv);
    if (indev && indev->driver && indev->driver->read_timer)
        lv_timer_set_period(indev->driver->read_timer, 10);

    /* Tick timer — 10ms */
    const esp_timer_create_args_t ta={.callback=tick_cb,.name="lv"};
    esp_timer_handle_t tt;
    ESP_ERROR_CHECK(esp_timer_create(&ta,&tt));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tt,LVGL_TICK_PERIOD_MS*1000));

    s_lvgl_mux=xSemaphoreCreateMutex();
    assert(s_lvgl_mux);
    ESP_LOGI(TAG,"Display ready %dx%d",LCD_H_RES,LCD_V_RES);
}

static void lvgl_task(void *arg)
{
    while (1) {
        /* portMAX_DELAY: always get the mutex, never skip a render */
        if (xSemaphoreTake(s_lvgl_mux, portMAX_DELAY) == pdTRUE) {
            uint32_t next = lv_timer_handler();
            xSemaphoreGive(s_lvgl_mux);
            /* Sleep exactly as LVGL requests, capped 1-10ms */
            if (next < 1)  next = 1;
            if (next > 10) next = 10;
            vTaskDelay(pdMS_TO_TICKS(next));
        }
    }
}

bool display_lvgl_lock(uint32_t ms) {
    return xSemaphoreTake(s_lvgl_mux,pdMS_TO_TICKS(ms))==pdTRUE;
}
void display_lvgl_unlock(void) { xSemaphoreGive(s_lvgl_mux); }

/* ── Touch ───────────────────────────────────────────────────── */
static void touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *d) {
    int x,y;
    if(touch_read(&x,&y)){
        d->point.x=(lv_coord_t)x; d->point.y=(lv_coord_t)y;
        d->state=LV_INDEV_STATE_PR;
    } else d->state=LV_INDEV_STATE_REL;
}

lv_disp_t *display_get(void)      { return s_disp;  }
void      *display_get_panel(void){ return s_panel; }

void display_lvgl_start(void) {
    xTaskCreatePinnedToCore(lvgl_task,"lvgl",LVGL_TASK_STACK_SIZE,
                            NULL,LVGL_TASK_PRIORITY,NULL,1);
}

void *display_get_frame_buffer(void)
{
    void *fb = NULL;
    if (s_panel)
        esp_lcd_rgb_panel_get_frame_buffer(s_panel, 1, &fb);
    return fb;
}
void display_backlight_set(uint8_t p) {
    gpio_set_level((gpio_num_t)PIN_LCD_BL,p>0?1:0);
}
