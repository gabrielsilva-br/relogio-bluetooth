idf_component_register(SRCS "main.c" "safety_core.c" "ui.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_lcd esp_driver_spi esp_driver_ledc esp_driver_gpio esp_timer app_update
                                     esp_partition esp_system nvs_flash bt esp_app_format esp_hw_support)
