cmake_minimum_required(VERSION 3.21)
project(gold VERSION 0.1.0 LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(GOLD_RELEASE_VERSION "${PROJECT_VERSION}" CACHE STRING "Version reported by Gold")

set(asset_header "")
foreach(pair "development_key|pubdevkey01.pem" "gold_upstart|gold.conf" "gold_init|gold.init")
    string(REPLACE "|" ";" parts "${pair}")
    list(GET parts 0 name)
    list(GET parts 1 file)
    set(path "${CMAKE_CURRENT_SOURCE_DIR}/assets/${file}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" data HEX)
    string(REGEX REPLACE "(..)" "0x\\1," data "${data}")
    string(APPEND asset_header "const char ${name}[] = {${data}0};\n")
endforeach()
# Kindlet assets from KindleModding/jb.sh at 4f88a1f8c0951736a1f89632ae32cbc62949ca98.
# Their license is retained in assets/kindlet/LICENSE.
foreach(pair "kindlet_keystore|developer.keystore" "kindlet_jar|json_simple-1.1.jar")
    string(REPLACE "|" ";" parts "${pair}")
    list(GET parts 0 name)
    list(GET parts 1 file)
    set(path "${CMAKE_CURRENT_SOURCE_DIR}/assets/kindlet/${file}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(READ "${path}" data HEX)
    string(LENGTH "${data}" length)
    math(EXPR length "${length} / 2")
    string(REGEX REPLACE "(..)" "0x\\1," data "${data}")
    string(APPEND asset_header "const unsigned char ${name}[] = {${data}};\nconst unsigned long ${name}_size = ${length};\n")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/assets.c" "${asset_header}")

add_library(cjson STATIC vendor/cjson/cJSON.c)
target_include_directories(cjson PUBLIC vendor/cjson)
find_package(SQLite3 REQUIRED)

# Build the event and socket components without libubox's unrelated
# JSON-C tools, Lua bindings, examples or shared libraries.
add_library(ubox STATIC
    vendor/libubox/uloop.c
    vendor/libubox/usock.c
    vendor/libubox/utils.c
)
set_target_properties(ubox PROPERTIES C_EXTENSIONS ON)
target_compile_definitions(ubox PRIVATE _GNU_SOURCE)
target_include_directories(ubox SYSTEM PUBLIC vendor)

add_library(openlipc INTERFACE)
target_include_directories(openlipc SYSTEM INTERFACE vendor/openlipc/include)
add_executable(gold
    "${CMAKE_CURRENT_BINARY_DIR}/assets.c"
    src/main.c

    src/core/files.c
    src/core/json.c
    src/core/process.c
    src/core/result.c
    src/core/storage.c

    src/install/boot.c
    src/install/bundle.c
    src/install/install.c
    src/install/migration.c
    src/install/plan.c
    src/install/receipt.c

    src/oxygen/commands.c
    src/oxygen/connection.c
    src/oxygen/network.c
    src/oxygen/pairing.c
    src/oxygen/setup.c

    src/platform/device.c
    src/platform/display.c
    src/platform/file_flags.c
    src/platform/firmware.c
    src/platform/integration.c
    src/platform/lipc.c
    src/platform/power.c
    src/platform/registry.c
    src/platform/reset.c
    src/platform/rootless.c
    src/platform/system.c
    src/platform/ui.c
    src/platform/usb.c
)
target_include_directories(gold PRIVATE src)
target_compile_definitions(gold PRIVATE _XOPEN_SOURCE=700 _DARWIN_C_SOURCE GOLD_VERSION="${GOLD_RELEASE_VERSION}")
target_compile_options(gold PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(gold PRIVATE cjson ubox openlipc SQLite::SQLite3 m ${CMAKE_DL_LIBS})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(gold PRIVATE _DEFAULT_SOURCE _GNU_SOURCE)
    target_link_libraries(gold PRIVATE rt pthread)
endif()
install(TARGETS gold RUNTIME DESTINATION bin)

option(GOLD_DEVICE "Enable Kindle FBInk display and power management" OFF)
if(GOLD_DEVICE)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "GOLD_DEVICE requires Linux")
    endif()
    find_path(EREADER_HAL_INCLUDE_DIR ereader_hal.h REQUIRED)
    find_library(EREADER_HAL_LIBRARY NAMES ereader-hal REQUIRED)
    find_path(FBINK_INCLUDE_DIR fbink.h REQUIRED)
    find_library(FBINK_LIBRARY NAMES fbink REQUIRED)
    target_include_directories(gold PRIVATE "${EREADER_HAL_INCLUDE_DIR}" "${FBINK_INCLUDE_DIR}")
    target_link_libraries(gold PRIVATE "${EREADER_HAL_LIBRARY}" "${FBINK_LIBRARY}")
    target_compile_definitions(gold PRIVATE GOLD_DEVICE)
endif()
