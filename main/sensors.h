#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef struct
{
    bool available;
    bool readable;
    double temperature;
    double humidity;
} aht20_reading_t;

typedef struct
{
    bool available;
    bool readable;
    double temperature;
    double pressure;
} bmp280_reading_t;

esp_err_t sensors_init(void);
esp_err_t sensors_read(aht20_reading_t *aht20, bmp280_reading_t *bmp280);
