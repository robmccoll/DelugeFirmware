cmake_minimum_required(VERSION 3.16)
project(deluge_desktop_headless LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(DELUGE_SIM_32BIT "Compile with -m32 to match RZ/A1 pointer width" OFF)
option(DELUGE_SIM_SANITIZE "Enable ASan + UBSan" ON)

add_executable(deluge_headless
    main.cpp
    fatfs_posix/ff_posix.cpp
)

target_include_directories(deluge_headless PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/fatfs_posix
    ${CMAKE_CURRENT_SOURCE_DIR}/platform
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/deluge
)

target_link_libraries(deluge_headless PRIVATE m)

if(DELUGE_SIM_32BIT)
    target_compile_options(deluge_headless PRIVATE -m32)
    target_link_options(deluge_headless PRIVATE -m32)
endif()

if(DELUGE_SIM_SANITIZE)
    target_compile_options(deluge_headless PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g)
    target_link_options(deluge_headless PRIVATE -fsanitize=address,undefined)
endif()
