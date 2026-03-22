#include "ntp_sync.h"
#include "config.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <time.h>
#include <sys/time.h>

static const char *TAG = "NTP";
static bool s_synced = false;

static void time_sync_cb(struct timeval *tv)
{
    ESP_LOGI(TAG, "Time synchronized");
    s_synced = true;

#ifdef TEST_DATE_OVERRIDE
    /* TEST: set to 25 Mar 2026 23:58 IST
     * Store as UTC: 23:58 IST = 18:28 UTC
     * settimeofday stores UTC, localtime_r+TZ converts to IST */
    setenv("TZ", "<+0530>-5:30", 1);
    tzset();
    /* 25 Mar 2026 23:58 IST = epoch 1774463280 (verified) */
    time_t fake = 1774463280;
    struct timeval fake_tv = { .tv_sec = fake, .tv_usec = 0 };
    settimeofday(&fake_tv, NULL);
    /* Verify */
    time_t chk; time(&chk); struct tm chktm; localtime_r(&chk, &chktm);
    ESP_LOGW(TAG, "TEST: Set to %02d:%02d %s %02d Mar",
             chktm.tm_hour%12?chktm.tm_hour%12:12, chktm.tm_min,
             chktm.tm_hour<12?"AM":"PM", chktm.tm_mday);
#endif
}

void ntp_init(void)
{
    /* Single server config — IDF v5.5 macro only supports 1 slot */
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    config.sync_cb = time_sync_cb;
    esp_netif_sntp_init(&config);

    /* IST = UTC+5:30 */
    setenv("TZ", "<+0530>-5:30", 1);
    tzset();
}

void ntp_deinit(void)
{
    esp_netif_sntp_deinit();
    s_synced = false;
}

bool ntp_wait_sync(uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (!s_synced && waited < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(500));
        waited += 500;
    }
    return s_synced;
}

bool ntp_is_synced(void) { return s_synced; }

void ntp_get_local_time(struct tm *timeinfo)
{
    time_t now;
    time(&now);
    localtime_r(&now, timeinfo);
}