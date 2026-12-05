# Pure C core (no IDF APIs). Write paths are compiled in only with CONFIG_FX3U_WRITE_ENABLE (D16).
idf_component_register(SRCS "fxproto.c" "fxdeploy.c" "fxmanifest.c" "fxsniff.c" "fxlinks.c" "fxbridge.c" "fxuri.c" "port_mbedtls.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES mbedtls)
if(CONFIG_FX3U_WRITE_ENABLE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE FX_CORE_WRITE_ALLOWED)
endif()
if(CONFIG_FX3U_BAUD_SWITCH)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE FX_CORE_BAUD_SWITCH)
endif()
if(CONFIG_FX3U_CLOCK_SET)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE FX_CORE_CLOCK_SET)
endif()
if(CONFIG_FX3U_MAILBOX)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE FX_CORE_MAILBOX)
endif()
