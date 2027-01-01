#include "api.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "esp_https_server.h"
#include "esp_log.h"
#include "cJSON.h"
#include "relay.h"
#include "auth.h"
#include "sensors.h"
#include "sdkconfig.h"
#include "network.h"
#include <time.h>
#include <stdint.h>
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "esp_flash.h"

extern const unsigned char server_crt_start[] asm("_binary_server_crt_start");
extern const unsigned char server_crt_end[] asm("_binary_server_crt_end");
extern const unsigned char server_key_start[] asm("_binary_server_key_start");
extern const unsigned char server_key_end[] asm("_binary_server_key_end");
static httpd_handle_t https = NULL;
static const char *TAG = "api";

static esp_err_t send_json(httpd_req_t *r, int status, cJSON *root)
{
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body)
        return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON allocation failed");
    char code[8];
    snprintf(code, sizeof(code), "%d", status);
    httpd_resp_set_status(r, status == 200 ? "200 OK" : status == 400 ? "400 Bad Request"
                                                    : status == 401   ? "401 Unauthorized"
                                                    : status == 404   ? "404 Not Found"
                                                                      : "500 Internal Server Error");
    httpd_resp_set_type(r, "application/json");
    esp_err_t err = httpd_resp_sendstr(r, body);
    free(body);
    return err;
}
static esp_err_t error_json(httpd_req_t *r, int status, const char *message)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "success", false);
    cJSON_AddStringToObject(j, "error", message);
    return send_json(r, status, j);
}
static bool read_body(httpd_req_t *r, char *buf, size_t cap)
{
    if (r->content_len <= 0 || (size_t)r->content_len >= cap)
        return false;
    int got = 0;
    while (got < r->content_len)
    {
        int n = httpd_req_recv(r, buf + got, r->content_len - got);
        if (n <= 0)
            return false;
        got += n;
    }
    buf[got] = '\0';
    return true;
}
static bool read_state_query(httpd_req_t *r, bool *on,
                             uint32_t *duration_seconds)
{
    *duration_seconds = 0;
    size_t query_len = httpd_req_get_url_query_len(r);
    if (query_len == 0)
        return false;
    char *query = calloc(query_len + 1, 1);
    if (!query)
        return false;
    bool found = false;
    if (httpd_req_get_url_query_str(r, query, query_len + 1) == ESP_OK)
    {
        char value[4];
        if (httpd_query_key_value(query, "state", value, sizeof(value)) == ESP_OK)
        {
            if (strcmp(value, "on") == 0)
            {
                *on = true;
                found = true;
            }
            else if (strcmp(value, "off") == 0)
            {
                *on = false;
                found = true;
            }
        }
        char duration[11];
        if (httpd_query_key_value(query, "duration", duration, sizeof(duration)) == ESP_OK ||
            httpd_query_key_value(query, "duration_seconds", duration, sizeof(duration)) == ESP_OK)
        {
            char *end = NULL;
            unsigned long parsed = strtoul(duration, &end, 10);
            if (end != duration && *end == '\0' && parsed <= UINT32_MAX)
                *duration_seconds = (uint32_t)parsed;
        }
    }
    free(query);
    return found;
}
static bool parse_relay_id(const char *uri, unsigned *id, bool *is_toggle)
{
    const char *prefix = "/api/v1/relays/";
    if (strncmp(uri, prefix, strlen(prefix)) != 0)
        return false;
    const char *p = uri + strlen(prefix);
    const char *query = strchr(p, '?');
    size_t path_len = query ? (size_t)(query - p) : strlen(p);
    char relay_path[32];
    if (path_len == 0 || path_len >= sizeof(relay_path))
        return false;
    memcpy(relay_path, p, path_len);
    relay_path[path_len] = '\0';

    char *end = NULL;
    long x = strtol(relay_path, &end, 10);
    if (end == relay_path || x < 1 || x > RELAY_COUNT)
        return false;
    if (*end == '\0')
        *is_toggle = false;
    else if (strcmp(end, "/toggle") == 0)
        *is_toggle = true;
    else
        return false;
    *id = (unsigned)x;
    return true;
}
static esp_err_t relays_handler(httpd_req_t *r)
{
    if (!auth_request_valid(r))
        return error_json(r, 401, "unauthorized");
    if (strcmp(r->uri, "/api/v1/relays") == 0 && r->method == HTTP_GET)
    {
        cJSON *root = cJSON_CreateObject(), *arr = cJSON_AddArrayToObject(root, "relays");
        for (unsigned i = 1; i <= RELAY_COUNT; ++i)
        {
            bool on;
            uint32_t duration_seconds;
            uint32_t seconds_remaining;
            relay_get(i, &on);
            relay_get_timing(i, &duration_seconds, &seconds_remaining);
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "id", i);
            cJSON_AddStringToObject(o, "state", on ? "on" : "off");
            cJSON_AddNumberToObject(o, "duration_seconds", duration_seconds);
            cJSON_AddNumberToObject(o, "seconds_remaining", seconds_remaining);
            cJSON_AddItemToArray(arr, o);
        }
        cJSON_AddBoolToObject(root, "success", true);
        return send_json(r, 200, root);
    }
    unsigned id;
    bool is_toggle = false;
    if (!parse_relay_id(r->uri, &id, &is_toggle))
        return error_json(r, 404, "relay not found");
    bool on = false;
    uint32_t duration_seconds = 0;
    if (is_toggle)
    {
        read_state_query(r, &on, &duration_seconds);
        char body[192];
        if (read_body(r, body, sizeof(body)))
        {
            cJSON *j = cJSON_Parse(body);
            cJSON *d = j ? cJSON_GetObjectItemCaseSensitive(j, "duration_seconds") : NULL;
            if (!d)
                d = j ? cJSON_GetObjectItemCaseSensitive(j, "duration") : NULL;
            if (d)
            {
                if (!cJSON_IsNumber(d) || d->valuedouble < 0 ||
                    d->valuedouble != (double)(uint32_t)d->valuedouble ||
                    d->valuedouble > UINT32_MAX)
                {
                    if (j)
                        cJSON_Delete(j);
                    return error_json(r, 400, "duration_seconds must be a non-negative integer");
                }
                duration_seconds = (uint32_t)d->valuedouble;
            }
            if (j)
                cJSON_Delete(j);
        }
        esp_err_t err = relay_toggle_for(id, &on, duration_seconds);
        if (err != ESP_OK)
            return error_json(r, 500, "relay toggle failed");
    }
    else if (read_state_query(r, &on, &duration_seconds))
    {
        esp_err_t err = relay_set_for(id, on, duration_seconds);
        if (err != ESP_OK)
            return error_json(r, 500, "relay set failed");
    }
    else
    {
        char body[192];
        if (!read_body(r, body, sizeof(body)))
        {
            if (r->method == HTTP_GET)
                relay_get(id, &on);
            else
                return error_json(r, 400, "invalid request body");
        }
        else
        {
            cJSON *j = cJSON_Parse(body);
            cJSON *s = j ? cJSON_GetObjectItemCaseSensitive(j, "state") : NULL;
            if (!cJSON_IsString(s) || !s->valuestring || (strcmp(s->valuestring, "on") && strcmp(s->valuestring, "off")))
            {
                if (j)
                    cJSON_Delete(j);
                return error_json(r, 400, "state must be on or off");
            }
            on = strcmp(s->valuestring, "on") == 0;
            cJSON *d = cJSON_GetObjectItemCaseSensitive(j, "duration_seconds");
            if (!d)
                d = cJSON_GetObjectItemCaseSensitive(j, "duration");
            if (d)
            {
                if (!cJSON_IsNumber(d) || d->valuedouble < 0 ||
                    d->valuedouble != (double)(uint32_t)d->valuedouble ||
                    d->valuedouble > UINT32_MAX)
                {
                    cJSON_Delete(j);
                    return error_json(r, 400, "duration_seconds must be a non-negative integer");
                }
                duration_seconds = (uint32_t)d->valuedouble;
            }
            cJSON_Delete(j);
            esp_err_t err = relay_set_for(id, on, duration_seconds);
            if (err != ESP_OK)
                return error_json(r, 500, "relay set failed");
        }
    }
    uint32_t seconds_remaining = 0;
    relay_get(id, &on);
    relay_get_timing(id, &duration_seconds, &seconds_remaining);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "success", true);
    cJSON_AddNumberToObject(out, "relay", id);
    cJSON_AddStringToObject(out, "state", on ? "on" : "off");
    cJSON_AddNumberToObject(out, "duration_seconds", duration_seconds);
    cJSON_AddNumberToObject(out, "seconds_remaining", seconds_remaining);
    return send_json(r, 200, out);
}
static esp_err_t sensors_handler(httpd_req_t *r)
{
    if (r->method != HTTP_GET)
        return error_json(r, 404, "endpoint not found");

    aht20_reading_t aht20;
    bmp280_reading_t bmp280;
    if (sensors_read(&aht20, &bmp280) != ESP_OK)
    {
        return error_json(r, 500, "sensor read failed");
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *aht20_json = cJSON_AddObjectToObject(root, "aht20");
    cJSON_AddStringToObject(aht20_json, "host", CONFIG_RELAY_HOSTNAME);
    cJSON_AddStringToObject(aht20_json, "sensor_type_name", "aht20");
    cJSON_AddBoolToObject(aht20_json, "available", aht20.available);
    cJSON_AddBoolToObject(aht20_json, "readable", aht20.readable);
    if (aht20.readable)
    {
        cJSON_AddNumberToObject(aht20_json, "temperature", aht20.temperature);
        cJSON_AddNumberToObject(aht20_json, "humidity", aht20.humidity);
    }

    cJSON *bmp280_json = cJSON_AddObjectToObject(root, "bmp280");
    cJSON_AddStringToObject(bmp280_json, "host", CONFIG_RELAY_HOSTNAME);
    cJSON_AddStringToObject(bmp280_json, "sensor_type_name", "bmp280");
    cJSON_AddBoolToObject(bmp280_json, "available", bmp280.available);
    cJSON_AddBoolToObject(bmp280_json, "readable", bmp280.readable);
    if (bmp280.readable)
    {
        cJSON_AddNumberToObject(bmp280_json, "temperature", bmp280.temperature);
        cJSON_AddNumberToObject(bmp280_json, "pressure", bmp280.pressure);
    }

    cJSON_AddBoolToObject(root, "success", true);
    time_t now = time(NULL);
    struct tm utc_time;
    char iso_time[21];
    gmtime_r(&now, &utc_time);
    strftime(iso_time, sizeof(iso_time), "%Y-%m-%dT%H:%M:%SZ", &utc_time);
    cJSON_AddNumberToObject(root, "unix_time", (double)now);
    cJSON_AddStringToObject(root, "iso_time", iso_time);
    cJSON_AddBoolToObject(root, "time_synced", network_time_synced());
    return send_json(r, 200, root);
}

static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason)
    {
    case ESP_RST_POWERON:
        return "power_on";
    case ESP_RST_EXT:
        return "external";
    case ESP_RST_SW:
        return "software";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "interrupt_watchdog";
    case ESP_RST_TASK_WDT:
        return "task_watchdog";
    case ESP_RST_WDT:
        return "watchdog";
    case ESP_RST_DEEPSLEEP:
        return "deep_sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "sdio";
    default:
        return "unknown";
    }
}

static esp_err_t status_handler(httpd_req_t *r)
{
    if (!auth_request_valid(r))
        return error_json(r, 401, "unauthorized");
    if (r->method != HTTP_GET)
        return error_json(r, 404, "endpoint not found");

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "success", true);
    cJSON_AddStringToObject(root, "host", CONFIG_RELAY_HOSTNAME);

    cJSON *board = cJSON_AddObjectToObject(root, "board");
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    cJSON_AddStringToObject(board, "model", "ESP32");
    cJSON_AddNumberToObject(board, "cores", chip.cores);
    cJSON_AddNumberToObject(board, "chip_revision", chip.revision);
    cJSON_AddBoolToObject(board, "wifi_supported",
                          (chip.features & CHIP_FEATURE_WIFI_BGN) != 0);
    cJSON_AddBoolToObject(board, "ble_supported",
                          (chip.features & CHIP_FEATURE_BLE) != 0);
    cJSON_AddBoolToObject(board, "bluetooth_supported",
                          (chip.features & CHIP_FEATURE_BT) != 0);
    cJSON_AddBoolToObject(board, "embedded_flash",
                          (chip.features & CHIP_FEATURE_EMB_FLASH) != 0);
    cJSON_AddBoolToObject(board, "embedded_psram",
                          (chip.features & CHIP_FEATURE_EMB_PSRAM) != 0);
    cJSON_AddStringToObject(board, "idf_version", esp_get_idf_version());
    cJSON_AddNumberToObject(board, "cpu_frequency_mhz",
                            CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    cJSON_AddStringToObject(board, "reset_reason", reset_reason_name(esp_reset_reason()));
    cJSON_AddNumberToObject(board, "uptime_seconds",
                            (double)(esp_timer_get_time() / 1000000LL));

    uint32_t flash_size = 0;
    if (esp_flash_get_size(esp_flash_default_chip, &flash_size) == ESP_OK)
        cJSON_AddNumberToObject(board, "flash_size_bytes", (double)flash_size);

    const esp_app_desc_t *app = esp_app_get_description();
    if (app)
    {
        cJSON *app_json = cJSON_AddObjectToObject(board, "app");
        cJSON_AddStringToObject(app_json, "version", app->version);
        cJSON_AddStringToObject(app_json, "project_name", app->project_name);
        cJSON_AddStringToObject(app_json, "compile_date", app->date);
        cJSON_AddStringToObject(app_json, "compile_time", app->time);
        char sha256[65];
        for (size_t i = 0; i < sizeof(app->app_elf_sha256); ++i)
            snprintf(&sha256[i * 2], 3, "%02x", app->app_elf_sha256[i]);
        cJSON_AddStringToObject(app_json, "elf_sha256", sha256);
    }

    cJSON *memory = cJSON_AddObjectToObject(root, "memory");
    cJSON_AddNumberToObject(memory, "free_bytes", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(memory, "minimum_free_bytes",
                            (double)esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(memory, "largest_free_block_bytes",
                            (double)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(memory, "free_internal_bytes",
                            (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(memory, "free_dma_bytes",
                            (double)heap_caps_get_free_size(MALLOC_CAP_DMA));

    network_status_t network;
    network_get_status(&network);
    cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddBoolToObject(wifi, "connected", network.connected);
    cJSON_AddBoolToObject(wifi, "interface_up", network.interface_up);
    cJSON_AddStringToObject(wifi, "ssid", network.ssid);
    cJSON_AddStringToObject(wifi, "hostname", network.hostname);
    char bssid[18];
    snprintf(bssid, sizeof(bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
             network.bssid[0], network.bssid[1], network.bssid[2],
             network.bssid[3], network.bssid[4], network.bssid[5]);
    cJSON_AddStringToObject(wifi, "bssid", network.bssid_valid ? bssid : "");
    cJSON_AddNumberToObject(wifi, "channel", network.channel);
    cJSON_AddNumberToObject(wifi, "rssi", network.rssi);
    cJSON_AddNumberToObject(wifi, "bandwidth_mhz", network.bandwidth_mhz);
    cJSON_AddStringToObject(wifi, "authmode", network.authmode);
    cJSON_AddStringToObject(wifi, "protocol", network.protocol);
    cJSON_AddNumberToObject(wifi, "protocol_flags", network.protocol_flags);
    cJSON_AddStringToObject(wifi, "power_save", network.power_save);
    cJSON_AddNumberToObject(wifi, "max_tx_power_quarter_dbm",
                            network.max_tx_power_quarter_dbm);
    cJSON_AddStringToObject(wifi, "country", network.country);
    cJSON_AddNumberToObject(wifi, "country_channel_start",
                            network.country_channel_start);
    cJSON_AddNumberToObject(wifi, "country_channel_count",
                            network.country_channel_count);
    char mac[18];
    snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X",
             network.mac[0], network.mac[1], network.mac[2],
             network.mac[3], network.mac[4], network.mac[5]);
    cJSON_AddStringToObject(wifi, "mac_address", mac);
    cJSON_AddStringToObject(wifi, "ipv4", network.ipv4);
    cJSON_AddStringToObject(wifi, "gateway", network.gateway);
    cJSON_AddStringToObject(wifi, "netmask", network.netmask);
    cJSON_AddStringToObject(wifi, "ipv6_link_local", network.ipv6_link_local);
    cJSON_AddStringToObject(wifi, "primary_dns", network.primary_dns);
    cJSON_AddStringToObject(wifi, "secondary_dns", network.secondary_dns);
    cJSON_AddNumberToObject(wifi, "mtu", network.mtu);
    cJSON_AddBoolToObject(wifi, "time_synced", network_time_synced());

    cJSON *relay_array = cJSON_AddArrayToObject(root, "relays");
    for (unsigned i = 1; i <= RELAY_COUNT; ++i)
    {
        bool on;
        uint32_t duration_seconds;
        uint32_t seconds_remaining;
        relay_get(i, &on);
        relay_get_timing(i, &duration_seconds, &seconds_remaining);
        cJSON *relay = cJSON_CreateObject();
        cJSON_AddNumberToObject(relay, "id", i);
        cJSON_AddStringToObject(relay, "state", on ? "on" : "off");
        cJSON_AddNumberToObject(relay, "duration_seconds", duration_seconds);
        cJSON_AddNumberToObject(relay, "seconds_remaining", seconds_remaining);
        cJSON_AddItemToArray(relay_array, relay);
    }

    aht20_reading_t aht20;
    bmp280_reading_t bmp280;
    cJSON *sensors = cJSON_AddObjectToObject(root, "sensors");
    if (sensors_read(&aht20, &bmp280) == ESP_OK)
    {
        cJSON *aht20_json = cJSON_AddObjectToObject(sensors, "aht20");
        cJSON_AddBoolToObject(aht20_json, "available", aht20.available);
        cJSON_AddBoolToObject(aht20_json, "readable", aht20.readable);
        if (aht20.readable)
        {
            cJSON_AddNumberToObject(aht20_json, "temperature", aht20.temperature);
            cJSON_AddNumberToObject(aht20_json, "humidity", aht20.humidity);
        }
        cJSON *bmp280_json = cJSON_AddObjectToObject(sensors, "bmp280");
        cJSON_AddBoolToObject(bmp280_json, "available", bmp280.available);
        cJSON_AddBoolToObject(bmp280_json, "readable", bmp280.readable);
        if (bmp280.readable)
        {
            cJSON_AddNumberToObject(bmp280_json, "temperature", bmp280.temperature);
            cJSON_AddNumberToObject(bmp280_json, "pressure", bmp280.pressure);
        }
    }

    time_t now = time(NULL);
    struct tm utc_time;
    char iso_time[21];
    gmtime_r(&now, &utc_time);
    strftime(iso_time, sizeof(iso_time), "%Y-%m-%dT%H:%M:%SZ", &utc_time);
    cJSON_AddNumberToObject(root, "unix_time", (double)now);
    cJSON_AddStringToObject(root, "iso_time", iso_time);
    return send_json(r, 200, root);
}

static esp_err_t not_found(httpd_req_t *r) { return error_json(r, 404, "endpoint not found"); }

esp_err_t api_start(void)
{
    httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
    conf.port_secure = CONFIG_RELAY_HTTPS_PORT;
    conf.httpd.max_uri_handlers = 9;
    conf.httpd.uri_match_fn = httpd_uri_match_wildcard;
    conf.servercert = server_crt_start;
    conf.servercert_len = server_crt_end - server_crt_start;
    conf.prvtkey_pem = server_key_start;
    conf.prvtkey_len = server_key_end - server_key_start;
    esp_err_t err = httpd_ssl_start(&https, &conf);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "HTTPS server start failed: %s", esp_err_to_name(err));
        return err;
    }
    httpd_uri_t relays_get = {.uri = "/api/v1/relays", .method = HTTP_GET, .handler = relays_handler};
    httpd_uri_t relay_any = {.uri = "/api/v1/relays/*", .method = HTTP_ANY, .handler = relays_handler};
    httpd_uri_t sensors_get = {.uri = "/api/v1/sensors", .method = HTTP_GET, .handler = sensors_handler};
    httpd_uri_t status_get = {.uri = "/api/v1/status", .method = HTTP_GET, .handler = status_handler};
    httpd_uri_t fallback = {.uri = "/*", .method = HTTP_ANY, .handler = not_found};
    httpd_register_uri_handler(https, &relays_get);
    httpd_register_uri_handler(https, &relay_any);
    httpd_register_uri_handler(https, &sensors_get);
    httpd_register_uri_handler(https, &status_get);
    httpd_register_uri_handler(https, &fallback);
    ESP_LOGI(TAG, "HTTPS API listening on port %d", CONFIG_RELAY_HTTPS_PORT);
    return ESP_OK;
}
