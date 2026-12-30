#include "relay.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const gpio_num_t relay_pins[RELAY_COUNT] = {
    GPIO_NUM_16, GPIO_NUM_17, GPIO_NUM_18, GPIO_NUM_19,
    GPIO_NUM_23, GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_27};
static bool relay_states[RELAY_COUNT];
static SemaphoreHandle_t relay_lock;
static const char *TAG = "relay";

esp_err_t relay_init(void)
{
    relay_lock = xSemaphoreCreateMutex();
    if (!relay_lock)
        return ESP_ERR_NO_MEM;

    for (unsigned i = 0; i < RELAY_COUNT; ++i)
    {
        /* Open-drain HIGH releases the line (Hi-Z); LOW sinks it. */
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << relay_pins[i],
            .mode = GPIO_MODE_OUTPUT_OD,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE};
        /* Preload the output latch to released/HIGH before enabling output mode. */
        esp_err_t err = gpio_set_level(relay_pins[i], 1);
        if (err != ESP_OK)
            return err;
        err = gpio_config(&cfg);
        if (err != ESP_OK)
            return err;
        err = gpio_set_level(relay_pins[i], 1); /* OFF = high impedance */
        if (err != ESP_OK)
            return err;
        relay_states[i] = false;
    }
    ESP_LOGI(TAG, "8 relay outputs initialized OFF (open-drain, no internal pulls)");
    return ESP_OK;
}

esp_err_t relay_set(unsigned id, bool on)
{
    if (id < 1 || id > RELAY_COUNT)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(relay_lock, portMAX_DELAY);
    esp_err_t err = gpio_set_level(relay_pins[id - 1], on ? 0 : 1);
    if (err == ESP_OK)
        relay_states[id - 1] = on;
    xSemaphoreGive(relay_lock);
    return err;
}

esp_err_t relay_toggle(unsigned id, bool *new_state)
{
    if (id < 1 || id > RELAY_COUNT || !new_state)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(relay_lock, portMAX_DELAY);
    bool next = !relay_states[id - 1];
    esp_err_t err = gpio_set_level(relay_pins[id - 1], next ? 0 : 1);
    if (err == ESP_OK)
        relay_states[id - 1] = next;
    *new_state = relay_states[id - 1];
    xSemaphoreGive(relay_lock);
    return err;
}

esp_err_t relay_get(unsigned id, bool *on)
{
    if (id < 1 || id > RELAY_COUNT || !on)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(relay_lock, portMAX_DELAY);
    *on = relay_states[id - 1];
    xSemaphoreGive(relay_lock);
    return ESP_OK;
}
