#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

esp_err_t control_init(void);
esp_err_t control_register_routes(httpd_handle_t server);
