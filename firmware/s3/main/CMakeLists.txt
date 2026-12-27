idf_component_register(SRCS "main.c" "storage.c" "fatname.c" "owner.c" "usbdrive.c" "bytering.c" "cmdargs.c" "pppserver.c" "wifi.c" "display.c" "gfx.c" "gfx_font_small.c" "gfx_fonts.c" "gfx_icons.c" "qr.c" "input.c" "ui.c" "uidraw.c" "saver.c" "uimodel.c" "tzlist.c" "uistate.c" "led.c" "led_model.c" "bbs.c" "phonebook.c" "phonefile.c" "telnet.c" "web.c" "webcss.c" "webform.c" "tls.c" "tlsreq.c" "tlspsk.c" "charset.c" "urlx.c" "httpx.c" "htmlfilter.c" "pagesplit.c" "jsonx.c" "wikipage.c" "wikitext.c" "wikiart.c" "wikidoc.c" "palmdoc.c" "gunzip.c" "picture.c" "picscale.c" "picdither.c" "gifenc.c" "gifdec.c" "webproxy.c" "pair.c" "pairlist.c" "usbfiles.c" "usbhost.c" "irhost.c" "rawlink.c" "hostlink.c" "irkey.c" "irtcp.c" INCLUDE_DIRS "." PRIV_REQUIRES irda esp_app_format esp_driver_uart esp_driver_gpio esp_driver_ledc esp_driver_rmt esp_driver_i2c esp_driver_pcnt esp_hw_support esp_timer fatfs wear_levelling vfs esp_partition espressif__esp_tinyusb esp_wifi esp_netif esp_event nvs_flash lwip esp_http_server espressif__mdns usb espressif__usb_host_msc mbedtls pngle espressif__esp_jpeg)

# usbdrive.c's MSC callbacks stand in for esp_tinyusb's: TinyUSB's calls to
# these go to the __wrap_ versions.
foreach(cb tud_msc_test_unit_ready_cb tud_msc_capacity_cb tud_msc_read10_cb tud_msc_write10_cb)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${cb}")
endforeach()

# tlspsk.c reaches into mbedTLS's handshake state (see there).
idf_component_get_property(mbedtls_dir mbedtls COMPONENT_DIR)
set_source_files_properties(tlspsk.c PROPERTIES INCLUDE_DIRECTORIES "${mbedtls_dir}/mbedtls/library")
