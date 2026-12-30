#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "esp_http_server.h"

esp_err_t auth_init(void);
bool auth_is_provisioned(void);
bool auth_request_valid(httpd_req_t *req);
esp_err_t auth_set_token(const char *token);
