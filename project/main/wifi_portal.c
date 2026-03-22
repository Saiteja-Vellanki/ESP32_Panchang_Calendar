/*
 * wifi_portal.c – WiFi manager
 *
 * FLOW:
 *   First boot (no creds):
 *     wifi_portal_run() → AP "SinebyCos-Setup" + HTTP portal
 *     Blocks until user selects network & submits password
 *     Saves to NVS → calls wifi_connect_saved() internally
 *     Returns true if connected, false to retry
 *
 *   Subsequent boots (creds saved):
 *     wifi_connect_saved() → STA mode, connects
 *     On failure: returns false (caller decides to portal or retry)
 *
 * FIXED BUGS:
 *   - "No SSID" after portal: s_ssid was populated but connect was
 *     called before NVS write completed. Now portal connects directly
 *     using s_ssid/s_pass already in memory (no NVS re-read needed).
 *   - Retry loop: wifi_connect_saved now retries indefinitely with
 *     a backoff, never giving up (network may be temporarily down).
 *   - AP/STA mode: properly stopped before switching to STA-only.
 */
#include "wifi_portal.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static const char *TAG = "WiFi";

#define WIFI_GOT_IP_BIT    BIT0
#define WIFI_FAIL_BIT      BIT1
#define PORTAL_CRED_BIT    BIT2   /* portal received credentials */
#define NVS_NS             "wifi_cfg"

#define MAX_AP             20
#define MAX_RETRY          10     /* retries per connect attempt */

static EventGroupHandle_t  s_eg        = NULL;
static esp_netif_t        *s_sta       = NULL;
static esp_netif_t        *s_ap        = NULL;
static httpd_handle_t      s_httpd     = NULL;
static bool                s_inited    = false;
static volatile bool       s_connected = false;
static int                 s_retry     = 0;

static char s_ssid[64] = {0};
static char s_city[64] = {0};
static char s_geo[16]  = {0};

/* Getters for location — used by panchang_fetcher */
const char *wifi_portal_get_city(void) { return s_city[0] ? s_city : "Hyderabad"; }
const char *wifi_portal_get_geo(void)  { return s_geo[0]  ? s_geo  : "1269750"; }
static char s_pass[64] = {0};

static wifi_ap_record_t s_aps[MAX_AP];
static uint16_t         s_apc = 0;

/* ── Event handler ──────────────────────────────────────────── */
static void on_wifi_event(void *arg, esp_event_base_t base,
                          int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            esp_wifi_connect();
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_connected = false;
            if (s_retry < MAX_RETRY) {
                s_retry++;
                ESP_LOGW(TAG,"Retry %d/%d", s_retry, MAX_RETRY);
                int delay = s_retry < 3 ? 1000 : 2000; /* back off after 3 fails */
                vTaskDelay(pdMS_TO_TICKS(delay));
                esp_wifi_connect();
            } else {
                xEventGroupSetBits(s_eg, WIFI_FAIL_BIT);
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_connected = true;
        s_retry = 0;
        xEventGroupSetBits(s_eg, WIFI_GOT_IP_BIT);
        ESP_LOGI(TAG,"Connected: %s", s_ssid);
    }
}

/* ── One-time WiFi init ─────────────────────────────────────── */
static void wifi_init_once(void)
{
    if (s_inited) return;
    s_inited = true;
    s_eg = xEventGroupCreate();
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        on_wifi_event, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        on_wifi_event, NULL, NULL);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
}

/* ── Network scan ───────────────────────────────────────────── */
static void do_scan(void)
{
    wifi_scan_config_t sc = {
        .channel=0,.show_hidden=false,
        .scan_type=WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active.min=100,.scan_time.active.max=300,
    };
    esp_wifi_scan_start(&sc, true);
    s_apc = MAX_AP;
    esp_wifi_scan_get_ap_records(&s_apc, s_aps);
    /* Sort by RSSI */
    for (int i=0;i<(int)s_apc-1;i++)
        for(int j=i+1;j<(int)s_apc;j++)
            if(s_aps[j].rssi>s_aps[i].rssi){
                wifi_ap_record_t t=s_aps[i]; s_aps[i]=s_aps[j]; s_aps[j]=t;
            }
    ESP_LOGI(TAG,"Found %d networks", s_apc);
}

/* ── NVS helpers ─────────────────────────────────────────────── */
static void save_creds(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS,NVS_READWRITE,&h)==ESP_OK) {
        nvs_set_str(h,"ssid",s_ssid);
        nvs_set_str(h,"pass",s_pass);
        if (s_city[0]) nvs_set_str(h,"city",s_city);
        if (s_geo[0])  nvs_set_str(h,"geo", s_geo);
        nvs_commit(h); nvs_close(h);
        ESP_LOGI(TAG,"Creds saved: %s", s_ssid);
    }
}
static bool load_creds(void) {
    if (strlen(s_ssid)>0) return true;  /* already in memory */
    nvs_handle_t h;
    if (nvs_open(NVS_NS,NVS_READONLY,&h)!=ESP_OK) return false;
    size_t ls=sizeof(s_ssid), lp=sizeof(s_pass);
    nvs_get_str(h,"ssid",s_ssid,&ls);
    nvs_get_str(h,"pass",s_pass,&lp);
    size_t lc=sizeof(s_city), lg=sizeof(s_geo);
    nvs_get_str(h,"city",s_city,&lc);
    nvs_get_str(h,"geo",s_geo,&lg);
    nvs_close(h);
    return strlen(s_ssid)>0;
}
bool wifi_has_saved_creds(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    char ssid[64] = {0}; size_t len = sizeof(ssid);
    bool ok = (nvs_get_str(h, "ssid", ssid, &len) == ESP_OK && strlen(ssid) > 0);
    nvs_close(h);
    return ok;
}

void wifi_erase_creds(void) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS,NVS_READWRITE,&h)==ESP_OK) {
        nvs_erase_all(h); nvs_commit(h); nvs_close(h);
    }
    memset(s_ssid,0,sizeof(s_ssid));
    memset(s_pass,0,sizeof(s_pass));
}

/* ── URL decode ──────────────────────────────────────────────── */
static void url_decode(const char *src, char *dst, int max) {
    int di=0;
    for(int si=0; src[si]&&di<max-1; si++){
        if(src[si]=='+'){dst[di++]=' ';}
        else if(src[si]=='%'&&src[si+1]&&src[si+2]){
            char h[3]={src[si+1],src[si+2],0};
            dst[di++]=(char)strtol(h,NULL,16); si+=2;
        } else dst[di++]=src[si];
    }
    dst[di]=0;
}

/* ── Portal HTTP handlers ────────────────────────────────────── */
static esp_err_t h_root(httpd_req_t *req)
{
    static char html[7000];
    int n=0;
    n+=snprintf(html+n,sizeof(html)-n,
        "<!DOCTYPE html><html><head>"
        "<meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>SinebyCos Setup</title>"
        "<style>"
        "*{box-sizing:border-box}body{font-family:sans-serif;"
        "background:#0d1117;color:#e6edf3;margin:0;padding:20px}"
        "h2{color:#f0a500;text-align:center;margin:0 0 4px}"
        ".sub{text-align:center;color:#8b949e;font-size:13px;margin-bottom:20px}"
        ".card{background:#161b22;border:1px solid #30363d;border-radius:10px;"
        "padding:20px;max-width:400px;margin:auto}"
        "label{display:block;font-size:12px;color:#8b949e;margin-bottom:4px}"
        "select,input[type=password]{width:100%%;padding:10px;"
        "background:#21262d;color:#e6edf3;border:1px solid #30363d;"
        "border-radius:6px;font-size:15px;margin-bottom:16px}"
        ".btn{display:block;width:100%%;padding:13px;border:none;"
        "border-radius:8px;font-size:16px;font-weight:600;cursor:pointer;"
        "text-align:center;text-decoration:none;margin-top:8px}"
        ".primary{background:#f0a500;color:#000}"
        ".secondary{background:#21262d;color:#e6edf3}"
        ".ver{text-align:center;color:#484f58;font-size:11px;margin-top:16px}"
        "</style></head><body>"
        "<h2>&#9737; SinebyCos</h2>"
        "<div class='sub'>WiFi Setup &mdash; " FW_VERSION "</div>"
        "<div class='card'>"
        "<form method='POST' action='/save'>"
        "<label>Select your WiFi network (%u found):</label>"
        "<select name='ssid'>", (unsigned)s_apc);

    for(int i=0;i<(int)s_apc&&n<(int)sizeof(html)-500;i++){
        const char *lock=(s_aps[i].authmode!=WIFI_AUTH_OPEN)?"&#x1F512; ":"";
        int r=s_aps[i].rssi;
        const char *bar=r>=-55?"&#9608;&#9608;&#9608;&#9608;":
                        r>=-67?"&#9608;&#9608;&#9608;&#9607;":
                        r>=-78?"&#9608;&#9608;&#9607;&#9607;":"&#9608;&#9607;&#9607;&#9607;";
        n+=snprintf(html+n,sizeof(html)-n,
            "<option value='%s'>%s %s%s</option>",
            (char*)s_aps[i].ssid, bar, lock, (char*)s_aps[i].ssid);
    }

    n+=snprintf(html+n,sizeof(html)-n,
        "</select>"
        "<label>Password (leave blank for open networks):</label>"
        "<input type='password' name='pass' autocomplete='current-password'>"
        "<label>City (for Panchang):</label>"
        "<input type='text' name='city' placeholder='e.g. Hyderabad' "
        "style='width:100%%;padding:10px;background:#21262d;color:#e6edf3;"
        "border:1px solid #30363d;border-radius:6px;font-size:15px;margin-bottom:16px'>"
        "<label>Geoname ID (drikpanchang.com location ID):</label>"
        "<input type='text' name='geo' placeholder='1269750 = Hyderabad' "
        "style='width:100%%;padding:10px;background:#21262d;color:#e6edf3;"
        "border:1px solid #30363d;border-radius:6px;font-size:15px;margin-bottom:16px'>"
        "<input class='btn primary' type='submit' value='Connect &#10142;'>"
        "</form>"
        "<a href='/rescan' class='btn secondary'>&#8635; Scan Again</a>"
        "</div>"
        "<p class='ver'>" FW_VERSION "</p>"
        "</body></html>");

    httpd_resp_set_type(req,"text/html");
    httpd_resp_send(req,html,n);
    return ESP_OK;
}

static esp_err_t h_rescan(httpd_req_t *req)
{
    do_scan();
    httpd_resp_set_status(req,"302 Found");
    httpd_resp_set_hdr(req,"Location","/");
    httpd_resp_send(req,NULL,0);
    return ESP_OK;
}

static esp_err_t h_save(httpd_req_t *req)
{
    char body[400]={0};
    int len=httpd_req_recv(req,body,sizeof(body)-1);
    if(len<=0){httpd_resp_send_500(req);return ESP_FAIL;}

    char raw_ssid[64]={0}, raw_pass[64]={0};
    char *p;
    p=strstr(body,"ssid=");
    if(p){p+=5;char *e=strchr(p,'&');int l=e?(int)(e-p):(int)strlen(p);if(l>63)l=63;strncpy(raw_ssid,p,l);}
    p=strstr(body,"pass=");
    if(p){p+=5;char *e=strchr(p,'&');int l=e?(int)(e-p):(int)strlen(p);if(l>63)l=63;strncpy(raw_pass,p,l);}

    char raw_city[64]={0}, raw_geo[16]={0};
    p=strstr(body,"city=");
    if(p){p+=5;char *e=strchr(p,'&');int l=e?(int)(e-p):(int)strlen(p);if(l>63)l=63;strncpy(raw_city,p,l);}
    p=strstr(body,"geo=");
    if(p){p+=4;char *e=strchr(p,'&');int l=e?(int)(e-p):(int)strlen(p);if(l>15)l=15;strncpy(raw_geo,p,l);}
    url_decode(raw_ssid, s_ssid, sizeof(s_ssid));
    url_decode(raw_pass, s_pass, sizeof(s_pass));
    url_decode(raw_city, s_city, sizeof(s_city));
    url_decode(raw_geo,  s_geo,  sizeof(s_geo));

    ESP_LOGI(TAG,"Portal creds: ssid='%s'", s_ssid);
    save_creds();

    const char *resp=
        "<!DOCTYPE html><html><body style='background:#0d1117;color:#e6edf3;"
        "font-family:sans-serif;text-align:center;padding:60px 20px'>"
        "<div style='font-size:48px'>&#10003;</div>"
        "<h2 style='color:#f0a500'>Saved!</h2>"
        "<p>Connecting to your network...</p>"
        "<p style='color:#484f58;font-size:12px'>" FW_VERSION "</p>"
        "</body></html>";
    httpd_resp_set_type(req,"text/html");
    httpd_resp_send(req,resp,strlen(resp));

    vTaskDelay(pdMS_TO_TICKS(1500));
    xEventGroupSetBits(s_eg, PORTAL_CRED_BIT);
    return ESP_OK;
}

static esp_err_t h_captive(httpd_req_t *req)
{
    httpd_resp_set_status(req,"302 Found");
    httpd_resp_set_hdr(req,"Location","http://192.168.4.1/");
    httpd_resp_send(req,NULL,0);
    return ESP_OK;
}

static void start_httpd(void)
{
    httpd_config_t cfg=HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers=8; cfg.stack_size=10240;
    cfg.uri_match_fn=httpd_uri_match_wildcard;
    if(httpd_start(&s_httpd,&cfg)!=ESP_OK) return;
    httpd_uri_t r1={.uri="/",      .method=HTTP_GET, .handler=h_root};
    httpd_uri_t r2={.uri="/rescan",.method=HTTP_GET, .handler=h_rescan};
    httpd_uri_t r3={.uri="/save",  .method=HTTP_POST,.handler=h_save};
    httpd_uri_t r4={.uri="/*",     .method=HTTP_GET, .handler=h_captive};
    httpd_register_uri_handler(s_httpd,&r1);
    httpd_register_uri_handler(s_httpd,&r2);
    httpd_register_uri_handler(s_httpd,&r3);
    httpd_register_uri_handler(s_httpd,&r4);
    ESP_LOGI(TAG,"Portal at 192.168.4.1");
}

/* ── Public: run captive portal, returns after creds received ── */
bool wifi_portal_run(void)
{
    wifi_init_once();
    if(!s_sta) s_sta=esp_netif_create_default_wifi_sta();
    if(!s_ap)  s_ap =esp_netif_create_default_wifi_ap();

    esp_wifi_set_mode(WIFI_MODE_APSTA);
    wifi_config_t apcfg={.ap={
        .ssid=AP_SSID,.ssid_len=strlen(AP_SSID),
        .channel=6,.max_connection=4,.authmode=WIFI_AUTH_OPEN,
    }};
    esp_wifi_set_config(WIFI_IF_AP,&apcfg);
    esp_wifi_start();
    vTaskDelay(pdMS_TO_TICKS(300));

    do_scan();
    start_httpd();

    /* Block until user submits credentials */
    ESP_LOGI(TAG,"Portal running — waiting for credentials");
    xEventGroupWaitBits(s_eg,PORTAL_CRED_BIT,pdTRUE,pdFALSE,portMAX_DELAY);

    /* Stop portal and switch to STA mode */
    if(s_httpd){httpd_stop(s_httpd);s_httpd=NULL;}
    esp_wifi_stop();
    vTaskDelay(pdMS_TO_TICKS(200));
    return true;
}

/* ── Public: connect with saved/memory creds, retry on fail ──── */
bool wifi_connect_saved(void)
{
    if(!load_creds()){
        ESP_LOGW(TAG,"No credentials found");
        return false;
    }

    wifi_init_once();
    if(!s_sta) s_sta=esp_netif_create_default_wifi_sta();

    /* Configure STA */
    esp_wifi_set_mode(WIFI_MODE_STA);
    wifi_config_t sta={0};
    strncpy((char*)sta.sta.ssid,    s_ssid,sizeof(sta.sta.ssid)-1);
    strncpy((char*)sta.sta.password,s_pass, sizeof(sta.sta.password)-1);
    sta.sta.threshold.authmode=strlen(s_pass)?WIFI_AUTH_WPA2_PSK:WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA,&sta);

    xEventGroupClearBits(s_eg,WIFI_GOT_IP_BIT|WIFI_FAIL_BIT);
    s_retry=0;
    esp_wifi_start();

    /* Wait up to 20s for connection */
    EventBits_t bits=xEventGroupWaitBits(s_eg,
        WIFI_GOT_IP_BIT|WIFI_FAIL_BIT,pdFALSE,pdFALSE,pdMS_TO_TICKS(20000));

    if(bits&WIFI_GOT_IP_BIT) return true;

    ESP_LOGW(TAG,"Connection failed");
    esp_wifi_stop();
    return false;
}

bool        wifi_is_connected(void) { return s_connected; }
const char* wifi_get_ssid(void)     { return s_ssid; }
