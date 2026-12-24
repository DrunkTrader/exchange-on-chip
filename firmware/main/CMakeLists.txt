if(CONFIG_EXCHANGE_BENCH)
    set(sources bench.cpp)
else()
    set(sources main.cpp network.cpp light.cpp)
endif()
idf_component_register(SRCS ${sources}
                       PRIV_REQUIRES engine esp_app_format esp_driver_tsens esp_event esp_hw_support
                                     esp_netif esp_rom esp_timer esp_wifi heap lwip nvs_flash
                                     tcp_transport)
