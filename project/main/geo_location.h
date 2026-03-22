#pragma once
#include <stdbool.h>

typedef struct {
    char  city[64];
    char  geo_id[16]; /* drikpanchang geoname-id, empty = use lat/lon */
    float lat;
    float lon;
    bool  ready;
} geo_location_t;

extern geo_location_t g_location;

/* Call once after WiFi connects — populates g_location */
void geo_location_fetch(void);
