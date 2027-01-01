#include "relay.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"

static const gpio_num_t relay_pins[RELAY_COUNT] = {
    GPIO_NUM_16, GPIO_NUM_17, GPIO_NUM_18, GPIO_NUM_19,
    GPIO_NUM_23, GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_27};
static bool relay_states[RELAY_COUNT];
static SemaphoreHandle_t relay_lock;
static esp_timer_handle_t relay_timers[RELAY_COUNT];
static uint32_t relay_durations[RELAY_COUNT];
static int64_t relay_deadlines_us[RELAY_COUNT];
static unsigned relay_timer_ids[RELAY_COUNT];
static const char *TAG = "relay";

static void relay_timer_callback(void *arg)
{
    unsigned id = *(unsigned *)arg;
    if (id < 1 || id > RELAY_COUNT)
        return;

    xSemaphoreTake(relay_lock, portMAX_DELAY);
    if (gpio_set_level(relay_pins[id - 1], 1) == ESP_OK)
    {
        relay_states[id - 1] = false;
        relay_durations[id - 1] = 0;
        relay_deadlines_us[id - 1] = 0;
    }
    xSemaphoreGive(relay_lock);
}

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
        relay_durations[i] = 0;
        relay_deadlines_us[i] = 0;
        relay_timer_ids[i] = i + 1;

        esp_timer_create_args_t timer_args = {
            .callback = relay_timer_callback,
            .arg = &relay_timer_ids[i],
            .dispatch_method = ESP_TIMER_TASK,
            .name = "relay-expiry"};
        err = esp_timer_create(&timer_args, &relay_timers[i]);
        if (err != ESP_OK)
            return err;
    }
    ESP_LOGI(TAG, "8 relay outputs initialized OFF (open-drain, no internal pulls)");
    return ESP_OK;
}

esp_err_t relay_set(unsigned id, bool on)
{
    return relay_set_for(id, on, 0);
}

esp_err_t relay_set_for(unsigned id, bool on, uint32_t duration_seconds)
{
    if (id < 1 || id > RELAY_COUNT)
        return ESP_ERR_INVALID_ARG;
    if (!on)
        duration_seconds = 0;

    xSemaphoreTake(relay_lock, portMAX_DELAY);
    esp_timer_stop(relay_timers[id - 1]);
    relay_durations[id - 1] = 0;
    relay_deadlines_us[id - 1] = 0;

    esp_err_t err = gpio_set_level(relay_pins[id - 1], on ? 0 : 1);
    if (err == ESP_OK)
    {
        relay_states[id - 1] = on;
        if (on && duration_seconds > 0)
        {
            relay_durations[id - 1] = duration_seconds;
            relay_deadlines_us[id - 1] =
                esp_timer_get_time() + (int64_t)duration_seconds * 1000000LL;
            err = esp_timer_start_once(relay_timers[id - 1],
                                       (uint64_t)duration_seconds * 1000000ULL);
            if (err != ESP_OK)
            {
                relay_durations[id - 1] = 0;
                relay_deadlines_us[id - 1] = 0;
            }
        }
    }
    xSemaphoreGive(relay_lock);
    return err;
}

esp_err_t relay_toggle(unsigned id, bool *new_state)
{
    return relay_toggle_for(id, new_state, 0);
}

esp_err_t relay_toggle_for(unsigned id, bool *new_state, uint32_t duration_seconds)
{
    if (id < 1 || id > RELAY_COUNT || !new_state)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(relay_lock, portMAX_DELAY);
    bool next = !relay_states[id - 1];
    esp_timer_stop(relay_timers[id - 1]);
    relay_durations[id - 1] = 0;
    relay_deadlines_us[id - 1] = 0;
    esp_err_t err = gpio_set_level(relay_pins[id - 1], next ? 0 : 1);
    if (err == ESP_OK)
    {
        relay_states[id - 1] = next;
        if (next && duration_seconds > 0)
        {
            relay_durations[id - 1] = duration_seconds;
            relay_deadlines_us[id - 1] =
                esp_timer_get_time() + (int64_t)duration_seconds * 1000000LL;
            err = esp_timer_start_once(relay_timers[id - 1],
                                       (uint64_t)duration_seconds * 1000000ULL);
            if (err != ESP_OK)
            {
                relay_durations[id - 1] = 0;
                relay_deadlines_us[id - 1] = 0;
            }
        }
    }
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

esp_err_t relay_get_timing(unsigned id, uint32_t *duration_seconds,
                           uint32_t *seconds_remaining)
{
    if (id < 1 || id > RELAY_COUNT || !duration_seconds || !seconds_remaining)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(relay_lock, portMAX_DELAY);
    *duration_seconds = relay_durations[id - 1];
    if (!relay_states[id - 1] || relay_deadlines_us[id - 1] <= 0)
    {
        *seconds_remaining = 0;
    }
    else
    {
        int64_t remaining = relay_deadlines_us[id - 1] - esp_timer_get_time();
        if (remaining <= 0)
            *seconds_remaining = 0;
        else
            *seconds_remaining = (uint32_t)((remaining + 999999LL) / 1000000LL);
    }
    xSemaphoreGive(relay_lock);
    return ESP_OK;
}
