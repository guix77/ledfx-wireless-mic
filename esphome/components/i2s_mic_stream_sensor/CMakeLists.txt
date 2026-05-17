idf_component_register(
    SRCS "i2s_udp_stream.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp_driver_i2s freertos lwip
)
