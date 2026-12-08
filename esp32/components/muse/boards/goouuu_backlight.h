// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "driver/gpio.h"

#define GOOUUU_LCD_BL GPIO_NUM_38

esp_err_t goouuu_backlight_start(void);
void goouuu_backlight_set(int percent);
/* Temporarily blank an initialized backlight during native radio startup. */
void goouuu_backlight_wifi_start(bool starting);
