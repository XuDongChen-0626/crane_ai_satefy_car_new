cmake_minimum_required(VERSION 3.16)
project(craner_remote_debug_client VERSION 0.3 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets Network)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets Network)

add_executable(craner_remote_debug_client
    src/main.cpp
    src/mainwindow.h
    src/mainwindow.cpp
    src/mqtt_client.h
    src/mqtt_client.cpp
)

target_link_libraries(craner_remote_debug_client PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Network
)

if(MSVC)
    target_compile_options(craner_remote_debug_client PRIVATE /utf-8 /W4)
else()
    target_compile_options(craner_remote_debug_client PRIVATE -Wall -Wextra)
endif()
