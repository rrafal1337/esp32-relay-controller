#include "api.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "esp_https_server.h"
#include "esp_log.h"
#include "cJSON.h"
#include "relay.h"
#include "auth.h"

extern const unsigned char server_crt_start[] asm("_binary_server_crt_start");
extern const unsigned char server_crt_end[]   asm("_binary_server_crt_end");
extern const unsigned char server_key_start[] asm("_binary_server_key_start");
extern const unsigned char server_key_end[]   asm("_binary_server_key_end");
static httpd_handle_t https = NULL;
static const char *TAG = "api";

static esp_err_t send_json(httpd_req_t *r, int status, cJSON *root)
{
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON allocation failed");
    char code[8]; snprintf(code, sizeof(code), "%d", status);
    httpd_resp_set_status(r, status == 200 ? "200 OK" : status == 400 ? "400 Bad Request" : status == 401 ? "401 Unauthorized" : status == 404 ? "404 Not Found" : "500 Internal Server Error");
    httpd_resp_set_type(r, "application/json");
    esp_err_t err = httpd_resp_sendstr(r, body);
    free(body);
    return err;
}
static esp_err_t error_json(httpd_req_t *r, int status, const char *message)
{
    cJSON *j = cJSON_CreateObject(); cJSON_AddBoolToObject(j, "success", false); cJSON_AddStringToObject(j, "error", message);
    return send_json(r, status, j);
}
static bool read_body(httpd_req_t *r, char *buf, size_t cap)
{
    if (r->content_len <= 0 || (size_t)r->content_len >= cap) return false;
    int got = 0;
    while (got < r->content_len) {
        int n = httpd_req_recv(r, buf + got, r->content_len - got);
        if (n <= 0) return false;
        got += n;
    }
    buf[got] = '\0'; return true;
}
static esp_err_t token_handler(httpd_req_t *r)
{
    if (auth_is_provisioned() && !auth_request_valid(r)) return error_json(r, 401, "valid current token required");
    char body[256];
    if (!read_body(r, body, sizeof(body))) return error_json(r, 400, "invalid request body");
    cJSON *j = cJSON_Parse(body);
    cJSON *v = j ? cJSON_GetObjectItemCaseSensitive(j, "new_token") : NULL;
    if (!cJSON_IsString(v) || !v->valuestring) { if (j) cJSON_Delete(j); return error_json(r, 400, "new_token must be a 64-character hexadecimal string"); }
    esp_err_t err = auth_set_token(v->valuestring);
    cJSON_Delete(j);
    if (err != ESP_OK) return error_json(r, 400, "token must be exactly 64 hexadecimal characters, or NVS write failed");
    cJSON *out = cJSON_CreateObject(); cJSON_AddBoolToObject(out, "success", true); cJSON_AddStringToObject(out, "status", "provisioned");
    return send_json(r, 200, out);
}
static bool parse_relay_id(const char *uri, unsigned *id, bool *is_toggle)
{
    const char *prefix = "/api/v1/relays/";
    if (strncmp(uri, prefix, strlen(prefix)) != 0) return false;
    const char *p = uri + strlen(prefix);
    char *end = NULL;
    long x = strtol(p, &end, 10);
    if (end == p || x < 1 || x > RELAY_COUNT) return false;
    *is_toggle = (strcmp(end, "/toggle") == 0);
    if (*end != '\0' && !*is_toggle) return false;
    *id = (unsigned)x;
    return true;
}
static esp_err_t relays_handler(httpd_req_t *r)
{
    if (!auth_request_valid(r)) return error_json(r, 401, "unauthorized");
    if (strcmp(r->uri, "/api/v1/relays") == 0 && r->method == HTTP_GET) {
        cJSON *root = cJSON_CreateObject(), *arr = cJSON_AddArrayToObject(root, "relays");
        for (unsigned i = 1; i <= RELAY_COUNT; ++i) { bool on; relay_get(i, &on); cJSON *o = cJSON_CreateObject(); cJSON_AddNumberToObject(o, "id", i); cJSON_AddStringToObject(o, "state", on ? "on" : "off"); cJSON_AddItemToArray(arr, o); }
        cJSON_AddBoolToObject(root, "success", true); return send_json(r, 200, root);
    }
    unsigned id; bool is_toggle = false;
    if (!parse_relay_id(r->uri, &id, &is_toggle)) return error_json(r, 404, "relay not found");
    bool on = false;
    if (r->method == HTTP_GET) relay_get(id, &on);
    else if (r->method == HTTP_PUT) {
        char body[96]; if (!read_body(r, body, sizeof(body))) return error_json(r, 400, "invalid request body");
        cJSON *j = cJSON_Parse(body); cJSON *s = j ? cJSON_GetObjectItemCaseSensitive(j, "state") : NULL;
        if (!cJSON_IsString(s) || !s->valuestring || (strcmp(s->valuestring,"on") && strcmp(s->valuestring,"off"))) { if (j) cJSON_Delete(j); return error_json(r, 400, "state must be on or off"); }
        on = strcmp(s->valuestring, "on") == 0; cJSON_Delete(j); relay_set(id, on);
    } else if (r->method == HTTP_POST && is_toggle) {
        relay_toggle(id, &on);
    } else return error_json(r, 404, "endpoint not found");
    cJSON *out = cJSON_CreateObject(); cJSON_AddBoolToObject(out, "success", true); cJSON_AddNumberToObject(out, "relay", id); cJSON_AddStringToObject(out, "state", on ? "on" : "off");
    return send_json(r, 200, out);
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
    if (err != ESP_OK) { ESP_LOGE(TAG, "HTTPS server start failed: %s", esp_err_to_name(err)); return err; }
    httpd_uri_t token = { .uri="/api/v1/auth/token", .method=HTTP_POST, .handler=token_handler };
    httpd_uri_t relays_get = { .uri="/api/v1/relays", .method=HTTP_GET, .handler=relays_handler };
    httpd_uri_t relay_get = { .uri="/api/v1/relays/*", .method=HTTP_GET, .handler=relays_handler };
    httpd_uri_t relay_put = { .uri="/api/v1/relays/*", .method=HTTP_PUT, .handler=relays_handler };
    httpd_uri_t relay_post = { .uri="/api/v1/relays/*", .method=HTTP_POST, .handler=relays_handler };
    httpd_uri_t fallback = { .uri="/*", .method=HTTP_ANY, .handler=not_found };
    httpd_register_uri_handler(https, &token);
    httpd_register_uri_handler(https, &relays_get);
    httpd_register_uri_handler(https, &relay_get);
    httpd_register_uri_handler(https, &relay_put);
    httpd_register_uri_handler(https, &relay_post);
    httpd_register_uri_handler(https, &fallback);
    ESP_LOGI(TAG, "HTTPS API listening on port %d", CONFIG_RELAY_HTTPS_PORT);
    return ESP_OK;
}
