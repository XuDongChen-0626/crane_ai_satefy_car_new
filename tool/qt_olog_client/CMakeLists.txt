cmake_minimum_required(VERSION 3.16)
project(craner_olog_client VERSION 0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets Network)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets Network)

add_executable(craner_olog_client
    src/main.cpp
    src/mainwindow.h
    src/mainwindow.cpp
    src/log_parser.h
    src/log_parser.cpp
    src/log_browser.h
    src/log_browser.cpp
    src/ota_dialog.h
    src/ota_dialog.cpp
    src/telnet_client.h
    src/telnet_client.cpp
    src/mcumgr_downloader.h
    src/mcumgr_downloader.cpp
)

target_link_libraries(craner_olog_client PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Network
)

if(MSVC)
    target_compile_options(craner_olog_client PRIVATE /utf-8)
endif()
