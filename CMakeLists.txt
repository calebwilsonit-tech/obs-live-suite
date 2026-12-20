cmake_minimum_required(VERSION 3.22)
project(obs-live-suite LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets Network)

set(SOURCES
    src/plugin.cpp
    src/session.cpp
    src/tiktok.cpp
    src/twitch.cpp
    src/youtube.cpp
    src/http.cpp
    src/hud.cpp
    src/chatdock.cpp
)

add_library(obs-live-suite MODULE ${SOURCES})
set_target_properties(obs-live-suite PROPERTIES PREFIX "")

target_include_directories(obs-live-suite PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(WIN32)
    find_package(CURL REQUIRED)
    set(OBS_INCLUDE_DIR "" CACHE PATH "Path to OBS libobs + frontend/api headers")
    set(OBS_LIB_DIR "" CACHE PATH "Path to obs.lib and obs-frontend-api.lib")
    set(DEPS_DIR "" CACHE PATH "Path to obs-deps windows x64")

    target_include_directories(obs-live-suite PRIVATE
        "${OBS_INCLUDE_DIR}"
        "${OBS_INCLUDE_DIR}/libobs"
        "${OBS_INCLUDE_DIR}/frontend/api"
        "${DEPS_DIR}/include"
    )
    target_link_directories(obs-live-suite PRIVATE
        "${OBS_LIB_DIR}"
        "${DEPS_DIR}/lib"
    )
    target_compile_definitions(obs-live-suite PRIVATE
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
    )
    target_link_libraries(obs-live-suite PRIVATE
        obs
        obs-frontend-api
        CURL::libcurl
        Qt6::Widgets
        Qt6::Network
    )
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(OBS REQUIRED IMPORTED_TARGET libobs obs-frontend-api)
    pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
    target_link_libraries(obs-live-suite PRIVATE
        PkgConfig::OBS
        PkgConfig::CURL
        Qt6::Widgets
        Qt6::Network
    )
endif()
