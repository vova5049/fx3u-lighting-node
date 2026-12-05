idf_component_register(SRCS "main.c" "plc_port.c" "node.c" "links.c"
                       INCLUDE_DIRS "."
                       REQUIRES fxcore esp_driver_uart esp_driver_gpio esp_wifi esp_netif esp_event
                                nvs_flash mqtt esp_timer esp_partition spi_flash
                                app_update esp_http_client mbedtls lwip json
                       EMBED_FILES "../keys/release_pub.bin" "../keys/links_pub.bin"
                       EMBED_TXTFILES "../keys/mqtt_ca.crt")
# Build identity for the boot log (prove this image).
execute_process(COMMAND git -C ${CMAKE_CURRENT_LIST_DIR} rev-parse --short=7 HEAD
                OUTPUT_VARIABLE FX_GIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git -C ${CMAKE_CURRENT_LIST_DIR} status --porcelain -- ..
                OUTPUT_VARIABLE FX_DIRTY OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(FX_DIRTY)
    set(FX_GIT "${FX_GIT}d")
endif()
string(TIMESTAMP FX_TIME "%y%m%d%H%M" UTC)  # build id <= 20 chars (HA version field)
string(TIMESTAMP FX_EPOCH "%s" UTC)       # time floor for TLS date checks before SNTP
target_compile_definitions(${COMPONENT_LIB} PRIVATE FX_BUILD_ID="${FX_GIT}-${FX_TIME}" FX_BUILD_EPOCH=${FX_EPOCH}LL)
