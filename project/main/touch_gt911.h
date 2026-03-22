#pragma once
#include <stdbool.h>
#include <stdint.h>

void touch_init(void);
bool touch_read(int *x, int *y);
