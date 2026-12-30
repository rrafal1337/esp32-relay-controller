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
static bool read_state_query(httpd_req_t *r, bool *on)
{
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
            relay_get(i, &on);
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "id", i);
            cJSON_AddStringToObject(o, "state", on ? "on" : "off");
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
    if (is_toggle)
    {
        relay_toggle(id, &on);
    }
    else if (read_state_query(r, &on))
    {
        relay_set(id, on);
    }
    else
    {
        char body[96];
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
            cJSON_Delete(j);
            relay_set(id, on);
        }
    }
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "success", true);
    cJSON_AddNumberToObject(out, "relay", id);
    cJSON_AddStringToObject(out, "state", on ? "on" : "off");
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
static esp_err_t not_found(httpd_req_t *r) { return error_json(r, 404, "endpoint not found"); }

esp_err_t api_start(void)
{
    httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();
    conf.port_secure = CONFIG_RELAY_HTTPS_PORT;
    conf.httpd.max_uri_handlers = 8;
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
    httpd_uri_t fallback = {.uri = "/*", .method = HTTP_ANY, .handler = not_found};
    httpd_register_uri_handler(https, &relays_get);
    httpd_register_uri_handler(https, &relay_any);
    httpd_register_uri_handler(https, &sensors_get);
    httpd_register_uri_handler(https, &fallback);
    ESP_LOGI(TAG, "HTTPS API listening on port %d", CONFIG_RELAY_HTTPS_PORT);
    return ESP_OK;
}
