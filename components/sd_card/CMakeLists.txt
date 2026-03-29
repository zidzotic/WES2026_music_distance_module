set(COMPONENT_SRCS "sd_card.c")
set(COMPONENT_ADD_INCLUDEDIRS ".")

set(COMPONENT_REQUIRES fatfs  sdmmc)

register_component()

