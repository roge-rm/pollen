idf_component_register(SRCS "main.c" "storage.c" INCLUDE_DIRS "." PRIV_REQUIRES irda esp_driver_uart esp_driver_gpio esp_driver_ledc esp_hw_support esp_timer fatfs wear_levelling vfs)
