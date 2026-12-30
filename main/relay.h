#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define RELAY_COUNT 8
esp_err_t relay_init(void);
esp_err_t relay_set(unsigned id, bool on);
esp_err_t relay_toggle(unsigned id, bool *new_state);
esp_err_t relay_get(unsigned id, bool *on);
