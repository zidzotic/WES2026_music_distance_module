idf_component_register(
    SRCS "hcsr04.c"
    INCLUDE_DIRS "."
    REQUIRES driver
    PRIV_REQUIRES esp_timer
)
