if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../mini_agent.ini")
    set(_MA_INI_SRC "${CMAKE_CURRENT_LIST_DIR}/../../../mini_agent.ini")
else()
    set(_MA_INI_SRC "${CMAKE_CURRENT_LIST_DIR}/../../../mini_agent.example.ini")
endif()

configure_file("${_MA_INI_SRC}" "${CMAKE_CURRENT_BINARY_DIR}/mini_agent.ini" COPYONLY)

idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES c_mini_agent nvs_flash esp_wifi esp_netif esp_event esp_http_client mbedtls esp_timer
    EMBED_TXTFILES "${CMAKE_CURRENT_BINARY_DIR}/mini_agent.ini"
)
