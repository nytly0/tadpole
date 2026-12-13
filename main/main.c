#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "driver/gpio.h"

#define WIFI_CONNECTED_BIT BIT0

static const char *TAG = "web_server";
static EventGroupHandle_t wifi_events;

// Each remote direction has its own output pin; buttons can be held together.
static const gpio_num_t forward_gpio = GPIO_NUM_5;
static const gpio_num_t backward_gpio = GPIO_NUM_18;
static const gpio_num_t left_gpio = GPIO_NUM_21;
static const gpio_num_t right_gpio = GPIO_NUM_4;

// CMake embeds these HTML files in the firmware image.
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const char help_html_start[] asm("_binary_help_html_start");
extern const char help_html_end[] asm("_binary_help_html_end");

// Send an embedded HTML file as the response body.
static esp_err_t send_html_file(httpd_req_t *req, const char *start, const char *end)
{
    esp_err_t err = httpd_resp_set_type(req, "text/html; charset=utf-8");
    if (err != ESP_OK) {
        return err;
    }

    return httpd_resp_send(req, start, end - start);
}

static esp_err_t root_get_handler(httpd_req_t *req)
{
    return send_html_file(req, index_html_start, index_html_end);
}

static esp_err_t help_get_handler(httpd_req_t *req)
{
    return send_html_file(req, help_html_start, help_html_end);
}

// Browser pages served by GET requests.
static const httpd_uri_t root_uri = {
    .uri     = "/",
    .method  = HTTP_GET,
    .handler = root_get_handler,
    .user_ctx = NULL
};

static const httpd_uri_t help_uri = {
    .uri     = "/help",
    .method  = HTTP_GET,
    .handler = help_get_handler,
    .user_ctx = NULL
};

static esp_err_t button_post_handler(httpd_req_t *req)
{
    char value;
    // Each direction's route passes its GPIO number in user_ctx.
    const gpio_num_t *gpio = req->user_ctx;

    if (req->content_len != 1 || httpd_req_recv(req, &value, 1) != 1 ||
        (value != '0' && value != '1')) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected 0 or 1");
        return ESP_FAIL;
    }

    ESP_ERROR_CHECK(gpio_set_level(*gpio, value == '1'));
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

// Hold sends "1"; release sends "0" to the matching output.
static const httpd_uri_t forward_uri = {
    .uri = "/forward",
    .method = HTTP_POST,
    .handler = button_post_handler,
    .user_ctx = (void *)&forward_gpio
};

static const httpd_uri_t backward_uri = {
    .uri = "/backward",
    .method = HTTP_POST,
    .handler = button_post_handler,
    .user_ctx = (void *)&backward_gpio
};

static const httpd_uri_t left_uri = {
    .uri = "/left",
    .method = HTTP_POST,
    .handler = button_post_handler,
    .user_ctx = (void *)&left_gpio
};

static const httpd_uri_t right_uri = {
    .uri = "/right",
    .method = HTTP_POST,
    .handler = button_post_handler,
    .user_ctx = (void *)&right_gpio
};

// Start the HTTP server and register the page and control routes.
static httpd_handle_t start_webserver(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;

    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_register_uri_handler(server, &root_uri);
        httpd_register_uri_handler(server, &help_uri);
        httpd_register_uri_handler(server, &forward_uri);
        httpd_register_uri_handler(server, &backward_uri);
        httpd_register_uri_handler(server, &left_uri);
        httpd_register_uri_handler(server, &right_uri);
        ESP_LOGI(TAG, "HTTP server started");
        return server;
    }

    ESP_LOGE(TAG, "Failed to start HTTP server");
    return NULL;
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    // Connect on startup, retry after disconnect, and record the assigned IP.
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "Wi-Fi disconnected, retrying...");
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void)
{
    // Set up Wi-Fi in station mode using the configured network credentials.
    wifi_events = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = CONFIG_TADPOLE_WIFI_SSID,
            .password = CONFIG_TADPOLE_WIFI_PASSWORD,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void)
{
    // Configure all direction pins as outputs and start with them off.
    gpio_config_t output_config = {
        .pin_bit_mask = (1ULL << forward_gpio) | (1ULL << backward_gpio) |
                        (1ULL << left_gpio) | (1ULL << right_gpio),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&output_config));
    ESP_ERROR_CHECK(gpio_set_level(forward_gpio, 0));
    ESP_ERROR_CHECK(gpio_set_level(backward_gpio, 0));
    ESP_ERROR_CHECK(gpio_set_level(left_gpio, 0));
    ESP_ERROR_CHECK(gpio_set_level(right_gpio, 0));

    // NVS is required by the Wi-Fi driver.
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    wifi_init_sta();

    // Start the web server only after Wi-Fi has assigned an IP address.
    xEventGroupWaitBits(wifi_events, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

    start_webserver();
}