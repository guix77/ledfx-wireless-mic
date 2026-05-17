idf_component_register(
    SRCS "ledfx_wireless_mic.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_i2s freertos lwip
)
