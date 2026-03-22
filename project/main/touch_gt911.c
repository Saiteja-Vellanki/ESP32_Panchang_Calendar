/*
 * touch_gt911.c  - FT3267 / FT5x06 touch driver for T-RGB 2.8"
 * Coordinate transform calibrated for T-RGB 2.8" round display
 */
#include "touch_gt911.h"
#include "config.h"
#include "driver/i2c.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "Touch";

#define FT_ADDR          0x38
#define FT_TOUCH_POINTS  0x02
#define FT_TOUCH1_XH     0x03

static esp_err_t ft_read(uint8_t reg, uint8_t *buf, size_t len)
{
    return i2c_master_write_read_device(XL9535_I2C_NUM, FT_ADDR,
                                        &reg, 1, buf, len,
                                        pdMS_TO_TICKS(50));
}

void touch_init(void)
{
    uint8_t val = 0;
    esp_err_t r = ft_read(0xA8, &val, 1);
    if (r == ESP_OK)
        ESP_LOGI(TAG, "FT3267 found, chip id=0x%02X", val);
    else
        ESP_LOGW(TAG, "FT3267 not found (err=%d)", r);
}

bool touch_read(int *x, int *y)
{
    uint8_t count = 0;
    if (ft_read(FT_TOUCH_POINTS, &count, 1) != ESP_OK) return false;
    count &= 0x0F;
    if (count == 0) return false;

    uint8_t pt[4];
    if (ft_read(FT_TOUCH1_XH, pt, 4) != ESP_OK) return false;

    int raw_x = ((pt[0] & 0x0F) << 8) | pt[1];
    int raw_y = ((pt[2] & 0x0F) << 8) | pt[3];

    /* T-RGB 2.8" FT3267 correct transform:
     * Sensor raw_x = horizontal (left=0, right=479)
     * Sensor raw_y = vertical   (top=0, bottom=479)
     * Display is NOT rotated — direct mapping works.
     * Mirror Y because sensor top=0 but display top=0 too (no mirror needed).
     * If still wrong, try: *x=raw_y, *y=479-raw_x */
    *x = raw_x;
    *y = raw_y;
    return true;
}