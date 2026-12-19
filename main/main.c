#include "control.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"

#define WIFI_CONNECTED_BIT BIT0
#define MAX_URI_HANDLERS 20

static const char *TAG = "tadpole";
static EventGroupHandle_t wifi_events;

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const char help_html_start[] asm("_binary_help_html_start");
extern const char help_html_end[] asm("_binary_help_html_end");
extern const char app_js_start[] asm("_binary_app_js_start");
extern const char app_js_end[] asm("_binary_app_js_end");
extern const char joy_min_js_start[] asm("_binary_joy_min_js_start");
extern const char joy_min_js_end[] asm("_binary_joy_min_js_end");
extern const char new_css_start[] asm("_binary_new_css_start");
extern const char new_css_end[] asm("_binary_new_css_end");
extern const char site_css_start[] asm("_binary_site_css_start");
extern const char site_css_end[] asm("_binary_site_css_end");

// Serve an embedded asset without copying it into a temporary buffer.
static esp_err_t send_embedded_file(httpd_req_t *req, const char *start,
                                    const char *end, const char *content_type) {
  esp_err_t err = httpd_resp_set_type(req, content_type);
  if (err != ESP_OK) {
    return err;
  }

  err = httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  if (err != ESP_OK) {
    return err;
  }

  return httpd_resp_send(req, start, end - start - 1);
}

static esp_err_t root_get_handler(httpd_req_t *req) {
  return send_embedded_file(req, index_html_start, index_html_end,
                            "text/html; charset=utf-8");
}

static esp_err_t help_get_handler(httpd_req_t *req) {
  return send_embedded_file(req, help_html_start, help_html_end,
                            "text/html; charset=utf-8");
}

static esp_err_t app_js_get_handler(httpd_req_t *req) {
  return send_embedded_file(req, app_js_start, app_js_end,
                            "application/javascript; charset=utf-8");
}

static esp_err_t joy_min_js_get_handler(httpd_req_t *req) {
  return send_embedded_file(req, joy_min_js_start, joy_min_js_end,
                            "application/javascript; charset=utf-8");
}

static esp_err_t new_css_get_handler(httpd_req_t *req) {
  return send_embedded_file(req, new_css_start, new_css_end,
                            "text/css; charset=utf-8");
}

static esp_err_t site_css_get_handler(httpd_req_t *req) {
  return send_embedded_file(req, site_css_start, site_css_end,
                            "text/css; charset=utf-8");
}

static const httpd_uri_t root_uri = {.uri = "/",
                                     .method = HTTP_GET,
                                     .handler = root_get_handler,
                                     .user_ctx = NULL};

static const httpd_uri_t help_uri = {.uri = "/help",
                                     .method = HTTP_GET,
                                     .handler = help_get_handler,
                                     .user_ctx = NULL};

static const httpd_uri_t app_js_uri = {.uri = "/app.js",
                                       .method = HTTP_GET,
                                       .handler = app_js_get_handler,
                                       .user_ctx = NULL};

static const httpd_uri_t joy_min_js_uri = {.uri = "/joy.min.js",
                                           .method = HTTP_GET,
                                           .handler = joy_min_js_get_handler,
                                           .user_ctx = NULL};

static const httpd_uri_t new_css_uri = {.uri = "/new.css",
                                        .method = HTTP_GET,
                                        .handler = new_css_get_handler,
                                        .user_ctx = NULL};

static const httpd_uri_t site_css_uri = {.uri = "/site.css",
                                         .method = HTTP_GET,
                                         .handler = site_css_get_handler,
                                         .user_ctx = NULL};

// Register the pages and delegate all motor routes to the control module.
static void start_webserver(void) {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.max_uri_handlers = MAX_URI_HANDLERS;

  httpd_handle_t server = NULL;
  ESP_ERROR_CHECK(httpd_start(&server, &config));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &root_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &help_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &app_js_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &joy_min_js_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &new_css_uri));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &site_css_uri));
  ESP_ERROR_CHECK(control_register_routes(server));

  ESP_LOGI(TAG, "HTTP server started");
}

// Connect on startup, retry after disconnect, and record the assigned IP.
static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    ESP_ERROR_CHECK(esp_wifi_connect());
  } else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {
    ESP_LOGW(TAG, "Wi-Fi disconnected, retrying...");
    esp_wifi_connect();
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
    xEventGroupSetBits(wifi_events, WIFI_CONNECTED_BIT);
  }
}

// Start station mode using Wi-Fi values kept in the local sdkconfig.
static void wifi_init_sta(void) {
  wifi_events = xEventGroupCreate();
  ESP_ERROR_CHECK(wifi_events == NULL ? ESP_ERR_NO_MEM : ESP_OK);
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  ESP_ERROR_CHECK(esp_netif_create_default_wifi_sta() == NULL ? ESP_ERR_NO_MEM
                                                              : ESP_OK);

  wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&config));
  ESP_ERROR_CHECK(esp_event_handler_instance_register(
      WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
  ESP_ERROR_CHECK(esp_event_handler_instance_register(
      IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

  wifi_config_t wifi_config = {
      .sta =
          {
              .ssid = CONFIG_TADPOLE_WIFI_SSID,
              .password = CONFIG_TADPOLE_WIFI_PASSWORD,
          },
  };

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
  ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void) {
  // Set outputs LOW and start the failsafe-controlled output task before
  // networking.
  ESP_ERROR_CHECK(control_init());

  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
      err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);

  wifi_init_sta();
  xEventGroupWaitBits(wifi_events, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE,
                      portMAX_DELAY);
  start_webserver();
}
