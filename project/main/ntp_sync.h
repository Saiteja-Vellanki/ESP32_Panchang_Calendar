#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

void ntp_init(void);
bool ntp_wait_sync(uint32_t timeout_ms);
bool ntp_is_synced(void);
void ntp_deinit(void);
void ntp_get_local_time(struct tm *timeinfo);