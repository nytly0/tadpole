#include "control.h"
#include "driver/gpio.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define PULSE_PERIOD_MS 400
#define COMMAND_TIMEOUT_MS 500
#define DEFAULT_DUTY_PERCENT 40
#define AUTO_TIMEOUT_MS 600000
#define OUTPUT_TASK_STACK_SIZE 3072
#define OUTPUT_TASK_PRIORITY 5
#define OUTPUT_TASK_INTERVAL_MS 10

static const char *TAG = "control";

static const gpio_num_t forward_gpio = GPIO_NUM_5;
static const gpio_num_t backward_gpio = GPIO_NUM_18;
static const gpio_num_t left_gpio = GPIO_NUM_21;
static const gpio_num_t right_gpio = GPIO_NUM_4;

// Protect command state shared by the HTTP handlers and the output task.
static portMUX_TYPE control_mux = portMUX_INITIALIZER_UNLOCKED;
static bool forward_active;
static bool backward_active;
static bool left_active;
static bool right_active;
static uint8_t duty_percent = DEFAULT_DUTY_PERCENT;
static uint32_t last_command_ms;
static bool auto_active;
static uint32_t auto_started_ms;
static uint8_t energy_percent = 50;

// Auto motion is non-blocking: each state records when its current interval
// began.
typedef enum { AUTO_MOVE, AUTO_SHORT_GAP, AUTO_FREEZE } auto_state_t;

typedef enum {
  MOVE_DART,
  MOVE_FORWARD_LEFT,
  MOVE_FORWARD_RIGHT,
  MOVE_RETREAT,
  MOVE_ZIGZAG
} auto_move_t;

static auto_state_t auto_state;
static auto_move_t auto_move;
static uint32_t auto_state_started_ms;
static uint32_t auto_state_duration_ms;
static uint8_t auto_moves_remaining;
static uint8_t consecutive_forward_moves;
static uint8_t retreat_turn;

// esp_timer provides a monotonic millisecond clock for the pulse and timeout.
static uint32_t millis(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

// Pick an inclusive random duration for an automatic movement or gap.
static uint32_t random_between(uint32_t minimum, uint32_t maximum) {
  return minimum + esp_random() % (maximum - minimum + 1);
}

// Clear every manual direction together when auto starts, stops, or is
// cancelled.
static void clear_direction_commands(void) {
  forward_active = false;
  backward_active = false;
  left_active = false;
  right_active = false;
}

// Choose weighted move types; after two forward moves, require a retreat.
static void auto_start_move(uint32_t now) {
  if (consecutive_forward_moves >= 2) {
    auto_move = MOVE_RETREAT;
  } else {
    uint32_t choice = esp_random() % 100;
    if (choice < 30) {
      auto_move = MOVE_DART;
    } else if (choice < 48) {
      auto_move = MOVE_FORWARD_LEFT;
    } else if (choice < 66) {
      auto_move = MOVE_FORWARD_RIGHT;
    } else if (choice < 86) {
      auto_move = MOVE_RETREAT;
    } else {
      auto_move = MOVE_ZIGZAG;
    }
  }

  if (auto_move == MOVE_RETREAT) {
    // A retreat may also turn, but never requests both sides at once.
    retreat_turn = (uint8_t)(esp_random() % 3);
    consecutive_forward_moves = 0;
    auto_state_duration_ms = random_between(400, 800);
  } else if (auto_move == MOVE_DART) {
    consecutive_forward_moves++;
    auto_state_duration_ms = random_between(300, 600);
  } else if (auto_move == MOVE_FORWARD_LEFT ||
             auto_move == MOVE_FORWARD_RIGHT) {
    consecutive_forward_moves++;
    auto_state_duration_ms = random_between(400, 800);
  } else {
    consecutive_forward_moves++;
    auto_state_duration_ms = 600;
  }

  auto_state = AUTO_MOVE;
  auto_state_started_ms = now;
}

// Start a burst with one to three moves; later transitions add gaps and a
// freeze.
static void auto_start_burst(uint32_t now) {
  auto_moves_remaining = (uint8_t)random_between(1, 3);
  auto_start_move(now);
}

// Advance the auto state machine using elapsed millis() time, never a blocking
// delay.
static void auto_update(uint32_t now) {
  if ((uint32_t)(now - auto_started_ms) >= AUTO_TIMEOUT_MS) {
    auto_active = false;
    clear_direction_commands();
    return;
  }

  if ((uint32_t)(now - auto_state_started_ms) < auto_state_duration_ms) {
    return;
  }

  if (auto_state == AUTO_MOVE) {
    auto_moves_remaining--;
    if (auto_moves_remaining > 0) {
      auto_state = AUTO_SHORT_GAP;
      auto_state_duration_ms = random_between(500, 1500);
      auto_state_started_ms = now;
    } else {
      auto_state = AUTO_FREEZE;
      // Calm uses the longest pause; playful scales it down to three seconds.
      auto_state_duration_ms = 8000 - energy_percent * 50;
      auto_state_started_ms = now;
    }
  } else if (auto_state == AUTO_SHORT_GAP) {
    auto_start_move(now);
  } else {
    auto_start_burst(now);
  }
}

// Map a control route to its requested state and enforce forward/back
// interlock.
static esp_err_t button_post_handler(httpd_req_t *req) {
  char value;
  const gpio_num_t *gpio = req->user_ctx;
  const gpio_num_t pin = *gpio;
  uint32_t now = millis();

  if (req->content_len != 1 || httpd_req_recv(req, &value, 1) != 1 ||
      (value != '0' && value != '1')) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected 0 or 1");
    return ESP_FAIL;
  }

  portENTER_CRITICAL(&control_mux);
  bool active = value == '1';
  if (auto_active && active) {
    // Any manual press cancels auto and stops everything before manual control.
    auto_active = false;
    clear_direction_commands();
  } else if (!auto_active) {
    if (pin == forward_gpio) {
      forward_active = active;
      if (active) {
        backward_active = false;
      }
    } else if (pin == backward_gpio) {
      backward_active = active;
      if (active) {
        forward_active = false;
      }
    } else if (pin == left_gpio) {
      left_active = active;
      if (active) {
        right_active = false;
      }
    } else if (pin == right_gpio) {
      right_active = active;
      if (active) {
        left_active = false;
      }
    }
  }
  last_command_ms = now;
  portEXIT_CRITICAL(&control_mux);

  httpd_resp_send(req, NULL, 0);
  return ESP_OK;
}

// A hold request activates its direction; a release request deactivates it.
static const httpd_uri_t forward_uri = {.uri = "/forward",
                                        .method = HTTP_POST,
                                        .handler = button_post_handler,
                                        .user_ctx = (void *)&forward_gpio};

static const httpd_uri_t backward_uri = {.uri = "/backward",
                                         .method = HTTP_POST,
                                         .handler = button_post_handler,
                                         .user_ctx = (void *)&backward_gpio};

static const httpd_uri_t left_uri = {.uri = "/left",
                                     .method = HTTP_POST,
                                     .handler = button_post_handler,
                                     .user_ctx = (void *)&left_gpio};

static const httpd_uri_t right_uri = {.uri = "/right",
                                      .method = HTTP_POST,
                                      .handler = button_post_handler,
                                      .user_ctx = (void *)&right_gpio};

// Read and validate either slider's whole-number percentage request.
static esp_err_t read_percentage(httpd_req_t *req, int *percentage) {
  char value[4];
  *percentage = 0;
  if (req->content_len < 1 || req->content_len > 3) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected 0 to 100");
    return ESP_FAIL;
  }

  size_t received = 0;
  while (received < req->content_len) {
    int result =
        httpd_req_recv(req, value + received, req->content_len - received);
    if (result <= 0) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid percentage");
      return ESP_FAIL;
    }
    received += (size_t)result;
  }

  for (size_t i = 0; i < received; i++) {
    if (value[i] < '0' || value[i] > '9') {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid percentage");
      return ESP_FAIL;
    }
    *percentage = *percentage * 10 + value[i] - '0';
  }
  if (*percentage > 100) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Value must be 0 to 100");
    return ESP_FAIL;
  }

  return ESP_OK;
}

// The duty slider controls the pulse width of forward and backward.
static esp_err_t duty_post_handler(httpd_req_t *req) {
  int duty = 0;
  if (read_percentage(req, &duty) != ESP_OK) {
    return ESP_FAIL;
  }

  uint32_t now = millis();
  portENTER_CRITICAL(&control_mux);
  duty_percent = (uint8_t)duty;
  last_command_ms = now;
  portEXIT_CRITICAL(&control_mux);

  httpd_resp_send(req, NULL, 0);
  return ESP_OK;
}

static const httpd_uri_t duty_uri = {.uri = "/duty",
                                     .method = HTTP_POST,
                                     .handler = duty_post_handler,
                                     .user_ctx = NULL};

// Refresh the failsafe while the browser still has one or more buttons held.
static esp_err_t heartbeat_post_handler(httpd_req_t *req) {
  uint32_t now = millis();
  if (req->content_len != 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected empty request");
    return ESP_FAIL;
  }

  portENTER_CRITICAL(&control_mux);
  last_command_ms = now;
  portEXIT_CRITICAL(&control_mux);

  httpd_resp_send(req, NULL, 0);
  return ESP_OK;
}

static const httpd_uri_t heartbeat_uri = {.uri = "/heartbeat",
                                          .method = HTTP_POST,
                                          .handler = heartbeat_post_handler,
                                          .user_ctx = NULL};

// Auto mode accepts only 0/1; either transition clears manual commands.
static esp_err_t auto_post_handler(httpd_req_t *req) {
  char value;
  if (req->content_len != 1 || httpd_req_recv(req, &value, 1) != 1 ||
      (value != '0' && value != '1')) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected 0 or 1");
    return ESP_FAIL;
  }

  uint32_t now = millis();
  portENTER_CRITICAL(&control_mux);
  clear_direction_commands();
  auto_active = value == '1';
  if (auto_active) {
    auto_started_ms = now;
    consecutive_forward_moves = 0;
    auto_start_burst(now);
  }
  last_command_ms = now;
  portEXIT_CRITICAL(&control_mux);

  httpd_resp_send(req, NULL, 0);
  return ESP_OK;
}

// Let the page reflect auto mode ending after its ten-minute limit.
static esp_err_t auto_get_handler(httpd_req_t *req) {
  char value;
  portENTER_CRITICAL(&control_mux);
  value = auto_active ? '1' : '0';
  portEXIT_CRITICAL(&control_mux);
  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_send(req, &value, 1);
}

// Energy maps directly to a freeze duration between eight and three seconds.
static esp_err_t energy_post_handler(httpd_req_t *req) {
  int energy = 0;
  if (read_percentage(req, &energy) != ESP_OK) {
    return ESP_FAIL;
  }

  portENTER_CRITICAL(&control_mux);
  energy_percent = (uint8_t)energy;
  portEXIT_CRITICAL(&control_mux);

  httpd_resp_send(req, NULL, 0);
  return ESP_OK;
}

// Return the current energy setting so reloaded pages show the firmware's
// value.
static esp_err_t energy_get_handler(httpd_req_t *req) {
  uint8_t energy;
  char value[3];
  size_t length;

  portENTER_CRITICAL(&control_mux);
  energy = energy_percent;
  portEXIT_CRITICAL(&control_mux);

  if (energy == 100) {
    memcpy(value, "100", 3);
    length = 3;
  } else if (energy >= 10) {
    value[0] = (char)('0' + energy / 10);
    value[1] = (char)('0' + energy % 10);
    length = 2;
  } else {
    value[0] = (char)('0' + energy);
    length = 1;
  }

  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_send(req, value, length);
}

static const httpd_uri_t auto_post_uri = {.uri = "/auto",
                                          .method = HTTP_POST,
                                          .handler = auto_post_handler,
                                          .user_ctx = NULL};

static const httpd_uri_t auto_get_uri = {.uri = "/auto",
                                         .method = HTTP_GET,
                                         .handler = auto_get_handler,
                                         .user_ctx = NULL};

static const httpd_uri_t energy_uri = {.uri = "/energy",
                                       .method = HTTP_POST,
                                       .handler = energy_post_handler,
                                       .user_ctx = NULL};

static const httpd_uri_t energy_get_uri = {.uri = "/energy",
                                           .method = HTTP_GET,
                                           .handler = energy_get_handler,
                                           .user_ctx = NULL};

// Stop immediately from the web UI, independent of the direction buttons.
static esp_err_t stop_post_handler(httpd_req_t *req) {
  uint32_t now = millis();

  if (req->content_len != 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected empty request");
    return ESP_FAIL;
  }

  portENTER_CRITICAL(&control_mux);
  auto_active = false;
  clear_direction_commands();
  last_command_ms = now;
  portEXIT_CRITICAL(&control_mux);

  httpd_resp_send(req, NULL, 0);
  return ESP_OK;
}

static const httpd_uri_t stop_uri = {.uri = "/stop",
                                     .method = HTTP_POST,
                                     .handler = stop_post_handler,
                                     .user_ctx = NULL};

// Update outputs without blocking HTTP handling; missing heartbeats stop all
// pins.
static void control_output_task(void *arg) {
  bool previous_forward = false;
  bool previous_backward = false;
  bool previous_left = false;
  bool previous_right = false;
  TickType_t last_wake = xTaskGetTickCount();

  while (true) {
    uint32_t now = millis();
    bool forward = false;
    bool backward = false;
    bool left = false;
    bool right = false;
    uint8_t duty;

    portENTER_CRITICAL(&control_mux);
    if (auto_active) {
      auto_update(now);
    } else if ((int32_t)(now - last_command_ms) >= COMMAND_TIMEOUT_MS) {
      clear_direction_commands();
    }

    if (auto_active && auto_state == AUTO_MOVE) {
      uint32_t move_elapsed = now - auto_state_started_ms;
      switch (auto_move) {
      case MOVE_DART:
        forward = true;
        break;
      case MOVE_FORWARD_LEFT:
        forward = true;
        left = true;
        break;
      case MOVE_FORWARD_RIGHT:
        forward = true;
        right = true;
        break;
      case MOVE_RETREAT:
        backward = true;
        left = retreat_turn == 1;
        right = retreat_turn == 2;
        break;
      case MOVE_ZIGZAG:
        forward = true;
        left = move_elapsed < 300;
        right = move_elapsed >= 300;
        break;
      }
    } else if (!auto_active) {
      forward = forward_active;
      backward = backward_active;
      left = left_active;
      right = right_active;
    }
    duty = duty_percent;
    portEXIT_CRITICAL(&control_mux);

    // Forward and backward share the configured software-pulse cycle.
    uint32_t on_time_ms = PULSE_PERIOD_MS * duty / 100;
    bool forward_output = forward && (now % PULSE_PERIOD_MS) < on_time_ms;
    bool backward_output = backward && (now % PULSE_PERIOD_MS) < on_time_ms;

    if (forward_output != previous_forward) {
      ESP_ERROR_CHECK(gpio_set_level(forward_gpio, forward_output));
      previous_forward = forward_output;
    }
    if (backward_output != previous_backward) {
      ESP_ERROR_CHECK(gpio_set_level(backward_gpio, backward_output));
      previous_backward = backward_output;
    }
    if (left != previous_left) {
      ESP_ERROR_CHECK(gpio_set_level(left_gpio, left));
      previous_left = left;
    }
    if (right != previous_right) {
      ESP_ERROR_CHECK(gpio_set_level(right_gpio, right));
      previous_right = right;
    }

    vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(OUTPUT_TASK_INTERVAL_MS));
  }
}

esp_err_t control_init(void) {
  gpio_config_t output_config = {
      .pin_bit_mask = (1ULL << forward_gpio) | (1ULL << backward_gpio) |
                      (1ULL << left_gpio) | (1ULL << right_gpio),
      .mode = GPIO_MODE_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  esp_err_t err = gpio_config(&output_config);
  if (err != ESP_OK) {
    return err;
  }

  ESP_ERROR_CHECK(gpio_set_level(forward_gpio, 0));
  ESP_ERROR_CHECK(gpio_set_level(backward_gpio, 0));
  ESP_ERROR_CHECK(gpio_set_level(left_gpio, 0));
  ESP_ERROR_CHECK(gpio_set_level(right_gpio, 0));
  last_command_ms = millis();

  if (xTaskCreate(control_output_task, "control_output", OUTPUT_TASK_STACK_SIZE,
                  NULL, OUTPUT_TASK_PRIORITY, NULL) != pdPASS) {
    ESP_LOGE(TAG, "Failed to create control output task");
    return ESP_FAIL;
  }

  return ESP_OK;
}

esp_err_t control_register_routes(httpd_handle_t server) {
  const httpd_uri_t *routes[] = {&forward_uri,    &backward_uri, &left_uri,
                                 &right_uri,      &duty_uri,     &heartbeat_uri,
                                 &auto_post_uri,  &auto_get_uri, &energy_uri,
                                 &energy_get_uri, &stop_uri};

  for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
    esp_err_t err = httpd_register_uri_handler(server, routes[i]);
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "Failed to register route %s: %s", routes[i]->uri,
               esp_err_to_name(err));
      return err;
    }
  }

  return ESP_OK;
}