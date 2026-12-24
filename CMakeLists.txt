# Builds the engine, the protocol, the relay and the tests on the PC. firmware/ builds engine/ and
# protocol/ for the chip. docs/BUILD.md has the commands.
cmake_minimum_required(VERSION 3.20)
project(exchange CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Needs vcpkg, which builds the libraries listed in vcpkg.json.
option(EXCHANGE_RELAY "Build the relay server" OFF)
option(EXCHANGE_ASAN "Find memory mistakes while running, and undefined behaviour except on MSVC" OFF)

if(MSVC)
    add_compile_options(/W4 /WX /permissive-)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Werror)
endif()
if(EXCHANGE_ASAN)
    if(MSVC)  # use the RelWithDebInfo configuration
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

add_library(engine engine/src/exchange.cpp engine/src/replay.cpp)
target_include_directories(engine PUBLIC engine/include)

add_library(protocol protocol/src/chip_session.cpp)
target_include_directories(protocol PUBLIC protocol/include)
target_link_libraries(protocol PUBLIC engine)

# The relay without its network code, so the tests need no libraries.
add_library(relay_core relay/relay_session.cpp relay/mirror.cpp)
target_include_directories(relay_core PUBLIC relay)
target_link_libraries(relay_core PUBLIC protocol)

if(EXCHANGE_RELAY)
    find_package(unofficial-usockets CONFIG REQUIRED)
    find_package(nlohmann_json CONFIG REQUIRED)
    find_path(UWEBSOCKETS_INCLUDE App.h PATH_SUFFIXES uwebsockets REQUIRED)
    add_executable(relay relay/main.cpp relay/lobby.cpp relay/bots.cpp)
    target_compile_definitions(relay PRIVATE UWS_NO_ZLIB)  # small messages, no compression
    target_include_directories(relay SYSTEM PRIVATE ${UWEBSOCKETS_INCLUDE})
    if(MSVC)  # a false alarm inside uWebSockets, given too late for main.cpp to silence it
        set_source_files_properties(relay/main.cpp PROPERTIES COMPILE_OPTIONS /wd4701)
    endif()
    target_link_libraries(relay PRIVATE relay_core unofficial::usockets::usockets
                          nlohmann_json::nlohmann_json)
endif()

add_executable(engine_test tests/engine_test.cpp)
target_link_libraries(engine_test PRIVATE engine)

add_executable(protocol_test tests/protocol_test.cpp)
find_package(Threads REQUIRED)
target_link_libraries(protocol_test PRIVATE relay_core Threads::Threads)

add_executable(replay tools/replay.cpp)
target_link_libraries(replay PRIVATE engine)

enable_testing()
add_test(NAME engine_test COMMAND engine_test)
add_test(NAME protocol_test COMMAND protocol_test)
