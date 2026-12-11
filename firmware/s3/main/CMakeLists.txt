idf_component_register(SRCS "main.c" "storage.c" "fatname.c" "owner.c" "usbdrive.c" "bytering.c" "cmdargs.c" "pppserver.c" "wifi.c" "display.c" "input.c" "ui.c" "uimodel.c" "uistate.c" "bbs.c" "phonebook.c" "phonefile.c" "telnet.c" "web.c" "webform.c" INCLUDE_DIRS "." PRIV_REQUIRES irda esp_app_format esp_driver_uart esp_driver_gpio esp_driver_ledc esp_driver_i2c esp_driver_pcnt esp_hw_support esp_timer fatfs wear_levelling vfs esp_partition espressif__esp_tinyusb esp_wifi esp_netif esp_event nvs_flash lwip esp_http_server espressif__mdns)

# usbdrive.c's MSC callbacks stand in for esp_tinyusb's: TinyUSB's calls to
# these go to the __wrap_ versions.
foreach(cb tud_msc_test_unit_ready_cb tud_msc_capacity_cb tud_msc_read10_cb tud_msc_write10_cb)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${cb}")
endforeach()
