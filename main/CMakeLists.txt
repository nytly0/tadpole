idf_component_register(
    SRCS "main.c" "control.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "index.html" "help.html" "app.js" "joy.min.js" "new.css" "site.css"
    REQUIRES driver esp_http_server esp_wifi esp_event nvs_flash esp_netif esp_timer esp_hw_support
)