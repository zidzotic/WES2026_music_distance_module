set(COMPONENT_SRCS
    "app_main.c"
    "link_crc.c"
    "uart_link_slave.c"
    
)


set(COMPONENT_ADD_INCLUDEDIRS
    ""
)

set(COMPONENT_EMBED_FILES
    "melody1.wav"
    "melody2.wav"
    "melody3.wav"
)


register_component()