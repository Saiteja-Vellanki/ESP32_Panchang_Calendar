#include "panchang_fetcher.h"
#include "geo_location.h"
#include "panchang_data.h"
#include "config.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static const char *TAG = "Panchang";

// HTTP response buffer
#define HTTP_BUF_SIZE   (64 * 1024)
static char *s_http_buf = NULL;
static int   s_http_len = 0;

panchang_data_t g_panchang = {0};

// ---------------------------------------------------------------
// Minimal HTML entity decoder (handles &amp; &quot; &#xNNNN; etc.)
// ---------------------------------------------------------------
static void decode_html_entities(char *str)
{
    char *src = str, *dst = str;
    while (*src) {
        if (*src == '&') {
            if (strncmp(src, "&amp;", 5) == 0)  { *dst++ = '&'; src += 5; }
            else if (strncmp(src, "&lt;", 4) == 0)   { *dst++ = '<'; src += 4; }
            else if (strncmp(src, "&gt;", 4) == 0)   { *dst++ = '>'; src += 4; }
            else if (strncmp(src, "&quot;", 6) == 0) { *dst++ = '"'; src += 6; }
            else if (strncmp(src, "&nbsp;", 6) == 0) { *dst++ = ' '; src += 6; }
            else { *dst++ = *src++; }
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
}

// ---------------------------------------------------------------
// Extract text between two HTML markers (first occurrence)
// Returns pointer to next position after end_marker (for chaining)
// ---------------------------------------------------------------
__attribute__((unused)) static const char *extract_between(const char *html,
                                   const char *start_marker,
                                   const char *end_marker,
                                   char *out_buf, size_t out_size)
{
    out_buf[0] = '\0';
    const char *p = strstr(html, start_marker);
    if (!p) return html;
    p += strlen(start_marker);
    const char *q = strstr(p, end_marker);
    if (!q) return html;
    size_t len = q - p;
    if (len >= out_size) len = out_size - 1;
    memcpy(out_buf, p, len);
    out_buf[len] = '\0';
    decode_html_entities(out_buf);
    return q + strlen(end_marker);
}

// ---------------------------------------------------------------
// Strip inline HTML tags from a string (keep text content only)
// ---------------------------------------------------------------
static void strip_html_tags(char *str)
{
    char *src = str, *dst = str;
    bool in_tag = false;
    while (*src) {
        if (*src == '<') { in_tag = true; src++; }
        else if (*src == '>') { in_tag = false; src++; }
        else if (!in_tag) { *dst++ = *src++; }
        else { src++; }
    }
    *dst = '\0';
    // Trim leading/trailing spaces
    while (*str == ' ' || *str == '\n' || *str == '\r') str++;
    // Already in place; trim from end
    char *end = str + strlen(str) - 1;
    while (end > str && (*end == ' ' || *end == '\n' || *end == '\r')) *end-- = '\0';
}

// ---------------------------------------------------------------
// DrikPanchang parser — actual HTML structure:
//   <div class="dpTableRow">
//     <div class="dpTableCell dpTableKey">Tithi</div>
//     <div class="dpTableCell dpTableValue">Shukla Panchami...</div>
//   </div>
// ---------------------------------------------------------------

// Extract text content of a div, stripping all inner tags
static void get_div_text(const char *start, const char *end_marker,
                         char *out, size_t out_size)
{
    out[0] = '\0';
    const char *end = strstr(start, end_marker);
    if (!end) return;
    size_t len = end - start;
    if (len >= out_size) len = out_size - 1;
    memcpy(out, start, len);
    out[len] = '\0';
    strip_html_tags(out);
    decode_html_entities(out);
    // Trim leading/trailing whitespace
    char *s = out;
    while (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t') s++;
    if (s != out) memmove(out, s, strlen(s)+1);
    char *e = out + strlen(out) - 1;
    while (e > out && (*e == ' ' || *e == '\n' || *e == '\r' || *e == '\t' || *e == ';')) *e-- = '\0';
}

// Find value in dpTableRow where key div contains label
static bool find_table_value(const char *html, const char *key_label,
                              char *out, size_t out_size)
{
    out[0] = '\0';
    const char *p = html;
    int row_count = 0;
    while ((p = strstr(p, "dpTableRow")) != NULL) {
        const char *key_div = strstr(p, "dpTableKey");
        if (!key_div) { p++; continue; }
        const char *key_gt = strchr(key_div, '>');
        if (!key_gt) { p++; continue; }
        key_gt++;
        const char *key_end = strstr(key_gt, "</div>");
        if (!key_end) { p++; continue; }
        char key_text[128];
        size_t klen = key_end - key_gt;
        if (klen >= sizeof(key_text)) klen = sizeof(key_text)-1;
        memcpy(key_text, key_gt, klen);
        key_text[klen] = '\0';
        strip_html_tags(key_text);
        decode_html_entities(key_text);
        char *ks = key_text;
        while (*ks == ' ' || *ks == '\n' || *ks == '\r') ks++;
        if (ks != key_text) memmove(key_text, ks, strlen(ks)+1);

        /* Log every key found (first 30) to identify correct key names */
        if (row_count < 30 && strlen(key_text) > 0)
            ESP_LOGI("PParser", "key[%02d]=[%s]", row_count, key_text);
        row_count++;

        if (strstr(key_text, key_label) == NULL) { p++; continue; }

        const char *val_div = strstr(key_end, "dpTableValue");
        if (strcmp(key_label, "Tithulu") == 0 || strcmp(key_label, "Tithi") == 0)
            ESP_LOGI("PVal", "Key matched [%s], val_div=%s", key_text, val_div ? "found" : "NULL");
        if (!val_div) { p++; continue; }
        const char *next_row = strstr(key_div+1, "dpTableRow");
        if (next_row && val_div > next_row) { p++; continue; }
        const char *val_gt = strchr(val_div, '>');
        if (!val_gt) { p++; continue; }
        val_gt++;

        /* Extract ALL text from value cell by finding the closing marker
         * of the outermost dpTableValue div. This captures nested content
         * like "Tritiya upto 11:56 PM" regardless of inner div structure. */
        {
            /* Find end of full value section — look for next dpTableRow or dpTableKey */
            const char *cell_end = next_row ? next_row : (val_gt + 2000);
            size_t cell_len = cell_end - val_gt;
            if (cell_len >= out_size) cell_len = out_size - 1;
            /* Copy entire cell HTML and strip all tags */
            char cell_buf[256] = {0};
            if (cell_len >= sizeof(cell_buf)) cell_len = sizeof(cell_buf) - 1;
            memcpy(cell_buf, val_gt, cell_len);
            cell_buf[cell_len] = 0;
            strip_html_tags(cell_buf);
            decode_html_entities(cell_buf);
            /* Collapse whitespace */
            char *r = cell_buf, *w = out; int sp = 1;
            while (*r && (size_t)(w - out) < out_size - 1) {
                if (*r == ' '||*r=='\n'||*r=='\r'||*r=='\t') {
                    if (!sp) { *w++ = ' '; sp = 1; }
                } else { *w++ = *r; sp = 0; }
                r++;
            }
            *w = 0;
            /* Trim */
            char *s2 = out;
            while (*s2 == ' ') s2++;
            if (s2 != out) memmove(out, s2, strlen(s2)+1);
            int l2 = strlen(out);
            while (l2 > 0 && out[l2-1] == ' ') out[--l2] = 0;
        }
        if (strlen(out) > 0) return true;
        p++;
    }
    return false;
}

static void parse_panchang_html(const char *html)
{
    panchang_data_t *p = &g_panchang;

    /* Anchor to the TODAY panchang section to avoid picking up
     * yesterday/tomorrow data from other sections on the page */
    const char *start = html;
    /* Try to find the main panchang card section */
    const char *anchor = strstr(html, "dpPanchangCard");
    if (!anchor) anchor = strstr(html, "dpTableCard");
    if (!anchor) anchor = strstr(html, "Panchang for Today");
    if (!anchor) anchor = strstr(html, "panchangForDay");
    if (anchor) {
        start = anchor;
        ESP_LOGI(TAG, "Anchored at offset %d, context: %.80s",
                 (int)(anchor-html), anchor);
    } else {
        ESP_LOGW(TAG, "No anchor found — trying dpSunriseSunset");
        /* Last resort: find the sunrise section which is always in today block */
        anchor = strstr(html, "dpSunriseSunset");
        if (!anchor) anchor = strstr(html, "id=\"panchang\"");
        if (!anchor) anchor = strstr(html, "gd-tithi");
        if (anchor) { start = anchor; ESP_LOGI(TAG, "Found alt anchor"); }
        else ESP_LOGW(TAG, "No anchor at all, using full HTML");
    }

    /* Find end of main panchang section to avoid reading other day data */
    const char *section_end = NULL;
    /* Look for next major section marker after our anchor */
    const char *markers[] = {
        "dpAuspiciousTime", "dpInauspiciousTime", "dpMuhurta",
        "dpVrat", "dpFestival", "dpNextDay", "Tomorrow",
        "id=\"next\"", "dpHinduCal", NULL
    };
    for (int mi = 0; markers[mi]; mi++) {
        const char *m = strstr(start + 100, markers[mi]);
        if (m && (!section_end || m < section_end)) section_end = m;
    }
    /* Use at most 30KB from anchor to limit search scope */
    size_t max_len = section_end ? (size_t)(section_end - start) : 30000;
    if (max_len > 30000) max_len = 30000;
    /* Copy section to temp buffer for safe bounded search */
    static char s_section[32000];
    if (max_len >= sizeof(s_section)) max_len = sizeof(s_section)-1;
    memcpy(s_section, start, max_len);
    s_section[max_len] = 0;
    start = s_section;
    ESP_LOGI(TAG, "Parsing section of %d bytes", (int)max_len);

    const char *first_row = strstr(start, "dpTableRow");
    if (!first_row) {
        ESP_LOGW(TAG, "dpTableRow not found in HTML");
        return;
    }

    /* ── Named key extraction — both English and Telugu key names ── */
    /* Core */
    find_table_value(start, "Tithi",           p->thithi,         MAX_STR_LEN);
    find_table_value(start, "Nakshatra",        p->nakshatra,      MAX_STR_LEN);
    find_table_value(start, "Yoga",             p->yoga,           MAX_STR_LEN);
    find_table_value(start, "Karana",           p->karana,         MAX_STR_LEN);
    find_table_value(start, "Weekday",          p->vara,           MAX_STR_LEN);
    find_table_value(start, "Paksha",           p->masa,           MAX_STR_LEN);
    if (!p->masa[0])
        find_table_value(start, "Amanta Month", p->masa,           MAX_STR_LEN);
    find_table_value(start, "Purnimanta Month", p->purnimanta,          MAX_STR_LEN);
    find_table_value(start, "Moonsign",         p->moonsign,       MAX_STR_LEN);
    find_table_value(start, "Sunsign",          p->sunsign,        MAX_STR_LEN);
    find_table_value(start, "Vikram Samvat",    p->samvatsara,     MAX_STR_LEN);
    find_table_value(start, "Shaka Samvat",     p->shaka_samvat,   MAX_STR_LEN);
    find_table_value(start, "Gujarati Samvat",  p->gujarati_samvat,MAX_STR_LEN);
    find_table_value(start, "Pravishte/Gate",   p->pravishte,      MAX_STR_LEN);
    /* Timing */
    find_table_value(start, "Sunrise",          p->sunrise,        sizeof(p->sunrise));
    find_table_value(start, "Sunset",           p->sunset,         sizeof(p->sunset));
    find_table_value(start, "Moonrise",         p->moonrise,       sizeof(p->moonrise));
    find_table_value(start, "Rahu Kalam",       p->rahu_kalam,     sizeof(p->rahu_kalam));
    find_table_value(start, "Yamagandam",       p->yamagandam,     sizeof(p->yamagandam));
    find_table_value(start, "Gulika Kalam",     p->gulika,         sizeof(p->gulika));
    find_table_value(start, "Abhijit",          p->abhijit,        sizeof(p->abhijit));

    /* ── Fallback: old Telugu key names ── */
    if (!p->thithi[0])    find_table_value(start,"Tithulu",    p->thithi,    MAX_STR_LEN);
    if (!p->nakshatra[0]) find_table_value(start,"Nakshatram", p->nakshatra, MAX_STR_LEN);
    if (!p->yoga[0])      find_table_value(start,"Yogalu",     p->yoga,      MAX_STR_LEN);
    if (!p->vara[0])      find_table_value(start,"Vara",       p->vara,      MAX_STR_LEN);
    if (!p->masa[0])      find_table_value(start,"Pakshamulu", p->masa,      MAX_STR_LEN);
    if (!p->samvatsara[0])find_table_value(start,"Vikram Samvat",p->samvatsara,MAX_STR_LEN);

    /* ── Index-based fallback for image-labelled rows ── */
    /* key[03]=Nakshatra, key[05]=Karana on Telugu site version */
    {
        const char *p2 = start; int ridx = 0;
        while ((p2 = strstr(p2, "dpTableRow")) != NULL) {
            const char *val_div = strstr(p2, "dpTableValue");
            const char *next_row = strstr(p2+1, "dpTableRow");
            if (val_div && (!next_row || val_div < next_row)) {
                const char *val_gt = strchr(val_div, '>');
                if (val_gt) {
                    val_gt++;
                    char tmp[MAX_STR_LEN] = {0};
                    const char *wrapper = strstr(val_gt, "dpTableValueWrapper");
                    if (wrapper && (!next_row || wrapper < next_row)) {
                        const char *wgt = strchr(wrapper, '>');
                        if (wgt) { wgt++; get_div_text(wgt, "</div>", tmp, MAX_STR_LEN); }
                    }
                    if (!tmp[0]) get_div_text(val_gt, "</div>", tmp, MAX_STR_LEN);
                    decode_html_entities(tmp);
                    if (ridx == 2 && tmp[0] && !p->thithi[0]) {
                        strncpy(p->thithi, tmp, MAX_STR_LEN-1);
                        char *u=strstr(p->thithi," upto"); if(!u)u=strstr(p->thithi," Upto"); if(u)*u=0;
                        ESP_LOGI(TAG,"Thithi from index 2: [%s]",p->thithi);
                    }
                    if (ridx == 3 && tmp[0] && !p->nakshatra[0]) {
                        strncpy(p->nakshatra, tmp, MAX_STR_LEN-1);
                        char *u=strstr(p->nakshatra," upto"); if(!u)u=strstr(p->nakshatra," Upto"); if(u)*u=0;
                        ESP_LOGI(TAG,"Nakshatra from index 3: [%s]",p->nakshatra);
                    }
                    if (ridx == 4 && tmp[0] && !p->yoga[0]) {
                        strncpy(p->yoga, tmp, MAX_STR_LEN-1);
                        char *u=strstr(p->yoga," upto"); if(!u)u=strstr(p->yoga," Upto"); if(u)*u=0;
                    }
                    if (ridx == 5 && tmp[0] && !p->karana[0]) {
                        strncpy(p->karana, tmp, MAX_STR_LEN-1);
                        char *u=strstr(p->karana," upto"); if(!u)u=strstr(p->karana," Upto"); if(u)*u=0;
                    }
                }
            }
            ridx++; p2++;
        }
    }
    // Trim " upto ..." suffix — keep only the name
    char *fields[] = {p->thithi, p->nakshatra, p->yoga, p->karana, NULL};
    for (int i = 0; fields[i]; i++) {
        char *u = strstr(fields[i], " upto");
        if (!u) u = strstr(fields[i], " Upto");
        if (u) *u = '\0';
    }

    /* Override vara with device weekday — site weekday can be wrong after sunset */
    {
        static const char *VARA_NAMES[] = {
            "Ravivara","Somavara","Mangalavara","Budhavara",
            "Guruvara","Shukravara","Shanivara"
        };
        time_t now2; time(&now2); struct tm tnow2; localtime_r(&now2,&tnow2);
        strncpy(p->vara, VARA_NAMES[tnow2.tm_wday % 7], MAX_STR_LEN-1);
        ESP_LOGI(TAG, "Vara overridden: wday=%d -> %s", tnow2.tm_wday, p->vara);
    }

    /* Fix Tithi/Yoga if only one char — HTML artifact, clear so index fallback retries */
    if (strlen(p->thithi) <= 1)  { p->thithi[0]  = 0; }
    if (strlen(p->yoga) <= 1)    { p->yoga[0]    = 0; }
    if (strlen(p->nakshatra) <= 1){ p->nakshatra[0] = 0; }

    ESP_LOGI(TAG, "Parsed: tithi=[%s] nak=[%s] yoga=[%s] kar=[%s] paksha=[%s] vara=[%s] sunrise=[%s]",
             p->thithi, p->nakshatra, p->yoga, p->karana, p->masa, p->vara, p->sunrise);
}

// ---------------------------------------------------------------
// HTTP event handler
// ---------------------------------------------------------------
static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id) {
    case HTTP_EVENT_ON_DATA:
        if (!esp_http_client_is_chunked_response(evt->client)) {
            if (s_http_len + evt->data_len < HTTP_BUF_SIZE - 1) {
                memcpy(s_http_buf + s_http_len, evt->data, evt->data_len);
                s_http_len += evt->data_len;
                s_http_buf[s_http_len] = '\0';
            }
        }
        break;
    default:
        break;
    }
    return ESP_OK;
}

// ---------------------------------------------------------------
// Fetch & parse panchang task
// ---------------------------------------------------------------
static void fetch_task(void *arg)
{
    if (!s_http_buf) {
        // Allocate from PSRAM — internal heap won't have 64KB free
        s_http_buf = heap_caps_malloc(HTTP_BUF_SIZE, MALLOC_CAP_SPIRAM);
        if (!s_http_buf)
            s_http_buf = malloc(HTTP_BUF_SIZE);
        if (!s_http_buf) {
            ESP_LOGE(TAG, "No memory for HTTP buffer");
            vTaskDelete(NULL);
            return;
        }
    }

    // Build URL with today's date
    struct tm tm_now = {0};
    time_t now;
    tzset(); /* ensure IST timezone applied before date calculation */
    time(&now);
    localtime_r(&now, &tm_now);

    /* Log exact time being used for URL to diagnose wrong-day issues */
    ESP_LOGI(TAG, "Device time: %02d-%02d-%04d %02d:%02d:%02d IST (wday=%d)",
             tm_now.tm_mday, tm_now.tm_mon+1, tm_now.tm_year+1900,
             tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec, tm_now.tm_wday);

    /* Sanity check: if year is 1970 NTP hasn't synced - abort */
    if (tm_now.tm_year + 1900 < 2024) {
        ESP_LOGW(TAG, "Date invalid (%d), NTP not synced - skipping fetch",
                 tm_now.tm_year + 1900);
        g_panchang.fetching = false;
        vTaskDelete(NULL);
        return;
    }

    /* Use geoname-id if city is known, lat/lon as fallback */
    if (g_location.geo_id[0]) {
        snprintf(g_panchang.drik_url, sizeof(g_panchang.drik_url),
                 "https://www.drikpanchang.com/panchang/day-panchang.html"
                 "?geoname-id=%s&lang=en&date=%02d-%02d-%04d",
                 g_location.geo_id,
                 tm_now.tm_mday, tm_now.tm_mon+1, tm_now.tm_year+1900);
    } else {
        snprintf(g_panchang.drik_url, sizeof(g_panchang.drik_url),
                 "https://www.drikpanchang.com/panchang/day-panchang.html"
                 "?lat=%.4f&lng=%.4f&lang=en&date=%02d-%02d-%04d",
                 g_location.lat, g_location.lon,
                 tm_now.tm_mday, tm_now.tm_mon+1, tm_now.tm_year+1900);
    }
    /* City: use detected name or show coordinates if unknown */
    if (g_location.city[0])
        strncpy(g_panchang.city, g_location.city, sizeof(g_panchang.city)-1);
    else
        snprintf(g_panchang.city, sizeof(g_panchang.city),
                 "%.2f,%.2f", g_location.lat, g_location.lon);
    ESP_LOGI(TAG, "URL: %s  city: %s", g_panchang.drik_url, g_panchang.city);

    ESP_LOGI(TAG, "Fetching: %s", g_panchang.drik_url);

    s_http_len = 0;
    g_panchang.fetching = true;

    esp_http_client_config_t config = {
        .url = g_panchang.drik_url,
        .event_handler = http_event_handler,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false,
        .buffer_size = 4096,
        .timeout_ms = 15000,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_err_t err = esp_http_client_perform(client);

    if (err == ESP_OK) {
        int status = esp_http_client_get_status_code(client);
        ESP_LOGI(TAG, "HTTP %d, len=%d", status, s_http_len);
        if (status == 200 && s_http_len > 500) {
            // Show last part of buffer — panchang data is near the end
            int dbg_off = s_http_len > 500 ? s_http_len - 500 : 0;
            ESP_LOGI(TAG, "HTML tail[-%d]: %.500s", 500, s_http_buf + dbg_off);
            // Search for key data markers
            const char *markers[] = {"dpPanchang", "panchang-details", "tithi-name",
                                     "Shukla", "Krishna", "AM", "PM", "Sunrise", NULL};
            for (int m = 0; markers[m]; m++) {
                const char *found = strstr(s_http_buf, markers[m]);
                if (found) {
                    ESP_LOGI(TAG, "Found '%s' at offset %d: %.200s",
                             markers[m], (int)(found - s_http_buf), found);
                    break;
                }
            }
            parse_panchang_html(s_http_buf);
            g_panchang.day   = tm_now.tm_mday;
            g_panchang.month = tm_now.tm_mon + 1;
            g_panchang.year  = tm_now.tm_year + 1900;
            g_panchang.data_valid = true;
            g_panchang.last_updated = now;
        } else {
            ESP_LOGW(TAG, "Bad response or empty");
        }
    } else {
        ESP_LOGE(TAG, "HTTP error: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    g_panchang.fetching = false;
    vTaskDelete(NULL);
}

void panchang_fetch_async(void)
{
    if (g_panchang.fetching) return;
    xTaskCreate(fetch_task, "panchang_fetch", 8192, NULL, 5, NULL);
}

void panchang_init(void)
{
    memset(&g_panchang, 0, sizeof(g_panchang));
    snprintf(g_panchang.thithi,    MAX_STR_LEN, "Loading...");
    snprintf(g_panchang.nakshatra, MAX_STR_LEN, "Loading...");
    snprintf(g_panchang.yoga,      MAX_STR_LEN, "Loading...");
    snprintf(g_panchang.vara,      MAX_STR_LEN, "Loading...");
}
