#pragma once
#include <stdbool.h>

#define FW_VERSION  "SBC-FW v1.0.0"
#define AP_SSID     "SinebyCos-Setup"

/* Check if credentials exist in NVS */
bool wifi_has_saved_creds(void);

/* Erase saved credentials */
void wifi_erase_creds(void);

/* Run captive portal — blocks until user submits credentials */
bool wifi_portal_run(void);

/* Connect using saved/memory credentials (single attempt, ~15s timeout) */
bool wifi_connect_saved(void);

/* Location configured via setup portal */
const char *wifi_portal_get_city(void);
const char *wifi_portal_get_geo(void);

/* Status */
bool        wifi_is_connected(void);
const char *wifi_get_ssid(void);
