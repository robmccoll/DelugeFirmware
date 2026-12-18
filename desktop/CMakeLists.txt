cmake_minimum_required(VERSION 3.16)
project(deluge_desktop_headless LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(DELUGE_SIM_32BIT "Compile with -m32 to match RZ/A1 pointer width" ON)
option(DELUGE_SIM_SANITIZE "Enable ASan + UBSan" ON)
set(SIMDE_INCLUDE_DIR "/tmp/simde/simde" CACHE PATH "Path to SIMDe include directory")
set(ARGON_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../build/_deps/argon-src/include" CACHE PATH "Path to Argon include directory")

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
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/NE10/inc
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/OSLikeStuff
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/deluge/version
    ${CMAKE_CURRENT_SOURCE_DIR}/../build/src/deluge/version
    ${SIMDE_INCLUDE_DIR}
    ${ARGON_INCLUDE_DIR}
)

target_compile_options(deluge_headless PRIVATE
    -DUSE_TASK_MANAGER=1
    -include ${CMAKE_CURRENT_SOURCE_DIR}/platform/desktop_compat.h
)

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    target_compile_options(deluge_headless PRIVATE -stdlib=libc++)
    target_link_options(deluge_headless PRIVATE -stdlib=libc++)
endif()

target_link_libraries(deluge_headless PRIVATE m)

if(DELUGE_SIM_32BIT)
    target_compile_options(deluge_headless PRIVATE -m32)
    target_link_options(deluge_headless PRIVATE -m32)
endif()

if(DELUGE_SIM_SANITIZE)
    target_compile_options(deluge_headless PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g)
    target_link_options(deluge_headless PRIVATE -fsanitize=address,undefined)
endif()
