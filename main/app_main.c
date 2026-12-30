#include "nvs_flash.h"
#include "esp_log.h"
#include "relay.h"
#include "auth.h"
#include "network.h"
#include "api.h"
#include "sensors.h"

static const char *TAG = "main";

void app_main(void)
{
    /* Establish safe relay outputs before networking or application services. */
    ESP_ERROR_CHECK(relay_init());
    ESP_ERROR_CHECK(sensors_init());

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGE(TAG, "NVS partition requires erase; refusing automatic erase to preserve credentials");
        ESP_ERROR_CHECK(err);
    }
    ESP_ERROR_CHECK(auth_init());
    ESP_ERROR_CHECK(network_start());
    ESP_ERROR_CHECK(api_start());

    if (auth_is_provisioned()) ESP_LOGI(TAG, "PROVISIONED: relay API requires Bearer token");
    else ESP_LOGE(TAG, "UNPROVISIONED: configure a valid API token in menuconfig; relays remain OFF");
}
