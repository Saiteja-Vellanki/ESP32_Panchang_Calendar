/*
 * geo_location.c — Auto-detect city and coordinates from IP address
 * Uses ip-api.com (free, no key, HTTP)
 * Called once after WiFi connects
 */
#include "geo_location.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "GeoLoc";

geo_location_t g_location = {
    .city   = "",       /* empty until auto-detected */
    .geo_id = "",       /* empty until auto-detected */
    .lat    = 17.3753f, /* Hyderabad fallback coords */
    .lon    = 78.4744f,
    .ready  = false,
};

static char s_buf[512];
static int  s_len = 0;

static esp_err_t http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        int space = (int)sizeof(s_buf) - s_len - 1;
        if (space > 0) {
            int copy = evt->data_len < space ? evt->data_len : space;
            memcpy(s_buf + s_len, evt->data, copy);
            s_len += copy;
            s_buf[s_len] = 0;
        }
    }
    return ESP_OK;
}

/* Minimal JSON string extractor — no malloc, no cJSON */
static bool json_str(const char *json, const char *key, char *out, int out_len)
{
    char search[64];
    snprintf(search, sizeof(search), "\"%s\":", key);
    const char *p = strstr(json, search);
    if (!p) return false;
    p += strlen(search);
    while (*p == ' ') p++;
    if (*p == '"') {
        p++;
        const char *e = strchr(p, '"');
        if (!e) return false;
        int len = (int)(e - p);
        if (len >= out_len) len = out_len - 1;
        memcpy(out, p, len);
        out[len] = 0;
        return true;
    }
    return false;
}

static float json_float(const char *json, const char *key)
{
    char search[64];
    snprintf(search, sizeof(search), "\"%s\":", key);
    const char *p = strstr(json, search);
    if (!p) return 0.0f;
    p += strlen(search);
    while (*p == ' ') p++;
    return strtof(p, NULL);
}


/* ── Indian city → drikpanchang geoname-id lookup ────────────── */
typedef struct { const char *city; const char *geo_id; } CityGeo;
static const CityGeo s_city_geo[] = {
    {"hyderabad",       "1269750"},
    {"secunderabad",    "1269750"},
    {"bengaluru",       "1277333"},
    {"bangalore",       "1277333"},
    {"mumbai",          "1275339"},
    {"delhi",           "1273294"},
    {"new delhi",       "1273294"},
    {"chennai",         "1264527"},
    {"kolkata",         "1275004"},
    {"pune",            "1259229"},
    {"ahmedabad",       "1279233"},
    {"jaipur",          "1269515"},
    {"surat",           "1255364"},
    {"lucknow",         "1264733"},
    {"nagpur",          "1262321"},
    {"visakhapatnam",   "1253573"},
    {"vizag",           "1253573"},
    {"bhopal",          "1275841"},
    {"patna",           "1260086"},
    {"coimbatore",      "1273865"},
    {"kochi",           "1273874"},
    {"indore",          "1269388"},
    {"thiruvananthapuram","1255174"},
    {"trivandrum",      "1255174"},
    {"vijayawada",      "1253415"},
    {"warangal",        "1253154"},
    {"madurai",         "1263780"},
    {"agra",            "1279259"},
    {"varanasi",        "1253405"},
    {NULL, NULL}
};

static const char *city_to_geo(const char *city)
{
    char lower[64] = {0};
    for (int i = 0; city[i] && i < 63; i++)
        lower[i] = (char)(city[i] >= 'A' && city[i] <= 'Z' ? city[i]+32 : city[i]);
    for (int i = 0; s_city_geo[i].city; i++) {
        if (strstr(lower, s_city_geo[i].city))
            return s_city_geo[i].geo_id;
    }
    return NULL; /* unknown city — fall back to lat/lon */
}

void geo_location_fetch(void)
{
    s_len = 0;
    memset(s_buf, 0, sizeof(s_buf));

    esp_http_client_config_t cfg = {
        .url            = "http://ip-api.com/json/?fields=city,lat,lon",
        .event_handler  = http_event,
        .timeout_ms     = 8000,
        .transport_type = HTTP_TRANSPORT_OVER_TCP,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = esp_http_client_perform(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK || s_len < 10) {
        ESP_LOGW(TAG, "Geo fetch failed — will retry or use lat/lon fallback");
        /* Keep coords as Hyderabad fallback, city/geo_id stay empty */
        return;
    }

    ESP_LOGI(TAG, "Geo response: %s", s_buf);

    char city[64] = {0};
    if (json_str(s_buf, "city", city, sizeof(city)) && city[0]) {
        strncpy(g_location.city, city, sizeof(g_location.city) - 1);
        const char *geo = city_to_geo(city);
        if (geo) strncpy(g_location.geo_id, geo, sizeof(g_location.geo_id)-1);
    }

    float lat = json_float(s_buf, "lat");
    float lon = json_float(s_buf, "lon");
    if (lat != 0.0f || lon != 0.0f) {
        g_location.lat = lat;
        g_location.lon = lon;
    }

    g_location.ready = true;
    ESP_LOGI(TAG, "Location: %s (%.4f, %.4f)", g_location.city, g_location.lat, g_location.lon);
}
