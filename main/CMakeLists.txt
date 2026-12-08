# CMakeLists.txt for NCLite ESP32-S3 Main Application
idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        driver
        nvs_flash
        esp_timer
    PRIV_REQUIRES
        wm_uart
        ma_uart
        cmd_parser
        printer_uart
        ble_spp
        soft_uart_rmt
        wm_uart_validator
        config
        gsm
        wifi_sta
        link_mode
        # Application layer (Step 4/5): MQTT publish + the weight merge.
        mqtt_client_svc
        wm_capture
        fota
        # standalone local pricing: offline extract/print + the local_test command
        local_pricing
)
