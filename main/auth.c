#include "auth.h"
#include <string.h>
#include "sdkconfig.h"
#include "esp_log.h"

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
    if (!token_format_valid(CONFIG_RELAY_API_TOKEN)) {
        provisioned = false;
        current_token[0] = '\0';
        ESP_LOGE(TAG, "API token is missing or invalid; configure a 64-character hexadecimal token in menuconfig");
        return ESP_OK;
    }
    memcpy(current_token, CONFIG_RELAY_API_TOKEN, TOKEN_HEX_LEN + 1);
    provisioned = true;
    ESP_LOGI(TAG, "API token loaded from menuconfig");
    return ESP_OK;
}

bool auth_is_provisioned(void) { return provisioned; }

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
    volatile unsigned char difference = 0;
    for (size_t i = 0; i < TOKEN_HEX_LEN; ++i) {
        difference |= (unsigned char)candidate[i] ^ (unsigned char)current_token[i];
    }
    return difference == 0;
}
