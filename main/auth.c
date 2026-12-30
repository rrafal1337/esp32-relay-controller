#include "auth.h"
#include <string.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "mbedtls/platform_util.h"

#define AUTH_NS "relay_auth"
#define AUTH_KEY "api_token"
#define TOKEN_HEX_LEN 64
static char current_token[TOKEN_HEX_LEN + 1];
static bool provisioned;
static const char *TAG = "auth";

static bool token_format_valid(const char *s)
{
    if (!s || strlen(s) != TOKEN_HEX_LEN) return false;
    for (size_t i = 0; i < TOKEN_HEX_LEN; ++i) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

esp_err_t auth_init(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(AUTH_NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        provisioned = false;
        current_token[0] = '\0';
        ESP_LOGW(TAG, "UNPROVISIONED: API token is not configured");
        return ESP_OK;
    }
    if (err != ESP_OK) return err;
    size_t len = sizeof(current_token);
    err = nvs_get_str(h, AUTH_KEY, current_token, &len);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        provisioned = false;
        current_token[0] = '\0';
        return ESP_OK;
    }
    if (err != ESP_OK || !token_format_valid(current_token)) {
        provisioned = false;
        current_token[0] = '\0';
        ESP_LOGE(TAG, "Stored token is invalid; remaining unprovisioned");
        return ESP_OK;
    }
    provisioned = true;
    ESP_LOGI(TAG, "API token loaded from NVS");
    return ESP_OK;
}

bool auth_is_provisioned(void) { return provisioned; }

esp_err_t auth_set_token(const char *token)
{
    if (!token_format_valid(token)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(AUTH_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, AUTH_KEY, token);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) {
        memcpy(current_token, token, TOKEN_HEX_LEN + 1);
        provisioned = true;
    }
    return err;
}

bool auth_request_valid(httpd_req_t *req)
{
    if (!provisioned) return false;
    char header[128];
    size_t n = httpd_req_get_hdr_value_len(req, "Authorization");
    if (n < 8 || n >= sizeof(header)) return false;
    if (httpd_req_get_hdr_value_str(req, "Authorization", header, sizeof(header)) != ESP_OK) return false;
    if (strncmp(header, "Bearer ", 7) != 0) return false;
    const char *candidate = header + 7;
    if (strlen(candidate) != TOKEN_HEX_LEN) return false;
    return mbedtls_ct_memcmp(candidate, current_token, TOKEN_HEX_LEN) == 0;
}
