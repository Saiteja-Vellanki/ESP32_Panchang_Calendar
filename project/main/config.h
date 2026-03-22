#pragma once

/* ── Firmware version ───────────────────────────────────────── */
#define FW_VERSION          "SBC-FW v1.1.0"
#define AP_SSID             "SinebyCos-Setup"

/* ── LCD Pins (T-RGB 2.8") ──────────────────────────────────── */
#define PIN_LCD_BL          46
#define PIN_LCD_HSYNC       47
#define PIN_LCD_VSYNC       41
#define PIN_LCD_DE          45
#define PIN_LCD_PCLK        42
#define PIN_LCD_D1          21
#define PIN_LCD_D2          18
#define PIN_LCD_D3          17
#define PIN_LCD_D4          16
#define PIN_LCD_D5          15
#define PIN_LCD_D6          14
#define PIN_LCD_D7          13
#define PIN_LCD_D8          12
#define PIN_LCD_D9          11
#define PIN_LCD_D10         10
#define PIN_LCD_D11         9
#define PIN_LCD_D13         7
#define PIN_LCD_D14         6
#define PIN_LCD_D15         5
#define PIN_LCD_D16         3
#define PIN_LCD_D17         2

/* ── I2C (XL9535 + GT911) ───────────────────────────────────── */
#define PIN_IIC_SCL         48
#define PIN_IIC_SDA         8
#define XL9535_I2C_NUM      I2C_NUM_0
#define XL9535_I2C_ADDR     0x20

/* ── XL9535 GPIO expander pins ──────────────────────────────── */
#define TP_RES_PIN          1
#define PWR_EN_PIN          2
#define LCD_CS_PIN          3
#define LCD_SDA_PIN         4
#define LCD_CLK_PIN         5
#define LCD_RST_PIN         6
#define SD_CS_PIN           7

/* ── Touch ──────────────────────────────────────────────────── */
#define PIN_TOUCH_INT       1

/* ── Display ────────────────────────────────────────────────── */
#define LCD_H_RES           480
#define LCD_V_RES           480
#define LCD_PIXEL_CLOCK_HZ  (18 * 1000 * 1000)   /* 18MHz — max stable for T-RGB */

/* ── LVGL ───────────────────────────────────────────────────── */
#define LVGL_TICK_PERIOD_MS     5           /* 5ms tick = 200fps max */
#define LVGL_TASK_STACK_SIZE    (32 * 1024)
#define LVGL_TASK_PRIORITY      5           /* higher than app (2) so render preempts */

/* ── NTP ────────────────────────────────────────────────────── */
#define NTP_SERVER1         "pool.ntp.org"
#define NTP_SERVER2         "time.google.com"

/* ── Panchang ───────────────────────────────────────────────── */
#define DRIK_LINK_TEMPLATE  "https://www.drikpanchang.com/telugu/panchanga/telugu-day-panchanga.html?geoname-id=1269843&date=%02d-%02d-%04d"
#define PANCHANG_REFRESH_MS (30 * 60 * 1000)
