#pragma once
#include <stdbool.h>

#define MAX_STR_LEN  64

typedef struct {
    /* Core panchang */
    char thithi[MAX_STR_LEN];
    char nakshatra[MAX_STR_LEN];
    char yoga[MAX_STR_LEN];
    char karana[MAX_STR_LEN];
    char vara[MAX_STR_LEN];           /* Weekday (panchang vara) */
    char masa[MAX_STR_LEN];           /* Paksha */
    char amanta_month[MAX_STR_LEN];   /* Amanta Month */
    char purnimanta[MAX_STR_LEN];     /* Purnimanta Month */
    char moonsign[MAX_STR_LEN];       /* Moon Sign */
    char sunsign[MAX_STR_LEN];        /* Sun Sign */
    char samvatsara[MAX_STR_LEN];     /* Vikram Samvat */
    char shaka_samvat[MAX_STR_LEN];
    char gujarati_samvat[MAX_STR_LEN];
    char pravishte[MAX_STR_LEN];
    char raja[MAX_STR_LEN];
    char mantri[MAX_STR_LEN];
    char sasyadhipati[MAX_STR_LEN];
    char dhanadhipati[MAX_STR_LEN];
    char rasadhipati[MAX_STR_LEN];
    /* Timings */
    char sunrise[32];
    char sunset[32];
    char moonrise[32];
    char rahu_kalam[32];
    char yamagandam[32];
    char gulika[32];
    char abhijit[32];
    char city[64];           /* configured city name */
    /* Meta */
    bool data_valid;
    bool fetching;
    int  day, month, year;
    long last_updated;
    char drik_url[256];
} panchang_data_t;

extern panchang_data_t g_panchang;
