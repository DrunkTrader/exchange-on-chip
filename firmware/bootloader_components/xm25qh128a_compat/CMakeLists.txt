idf_component_register(SRCS "xm25qh128a_compat.c"
                       PRIV_REQUIRES bootloader_support esp_rom spi_flash
                       WHOLE_ARCHIVE)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=bootloader_flash_xmc_startup")
