set(src_dirs
            usb_probe
            usb_host_port
            uvc_camera
            web_stream
            wifi_link
            web_server
            power_mgr
            log_ring)

set(include_dirs
            board
            usb_probe
            usb_host_port
            uvc_camera
            web_stream
            wifi_link
            web_server
            power_mgr
            log_ring)

set(requires
            driver
            esp_driver_gpio
            esp_driver_tsens
            esp_psram
            esp_system
            usb
            espressif__usb_host_uvc
            esp_wifi
            esp_event
            esp_netif
            esp_http_server
            nvs_flash)

idf_component_register(SRC_DIRS ${src_dirs} INCLUDE_DIRS ${include_dirs} REQUIRES ${requires})
component_compile_options(-ffast-math -O3 -Wno-error=format -Wno-format)
