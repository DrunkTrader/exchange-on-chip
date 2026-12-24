# ESP-IDF v5.5 project that runs the engine on the ESP32-S3. docs/BUILD.md has the build commands.
cmake_minimum_required(VERSION 3.16)
set(COMPONENTS main)  # build only what main needs
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# ESP-IDF v5.5 defaults to gnu++2b. The last -std wins, so the chip uses C++20 like the PC build.
idf_build_set_property(CXX_COMPILE_OPTIONS "-std=gnu++20" APPEND)
project(exchange_firmware)
