cmake_minimum_required(VERSION 3.20)
project(palco_engine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(PALCO_SANITIZE "Compilar com AddressSanitizer/UBSan" OFF)

find_package(Threads REQUIRED)

# miniaudio: drivers de áudio (Core Audio, WASAPI, AAudio, ALSA...) e decodificação.
add_library(miniaudio STATIC src/miniaudio_impl.c)
target_include_directories(miniaudio PUBLIC third_party/miniaudio)
target_link_libraries(miniaudio PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX AND NOT APPLE)
  target_link_libraries(miniaudio PUBLIC m)
endif()

# Núcleo do motor: não depende de nenhum driver de áudio.
add_library(palco_core STATIC src/Engine.cpp)
target_include_directories(palco_core PUBLIC include)

add_library(palco_io STATIC src/SongLoader.cpp)
target_link_libraries(palco_io PUBLIC palco_core miniaudio)

if(MSVC)
  target_compile_options(palco_core PRIVATE /W4)
else()
  target_compile_options(palco_core PRIVATE -Wall -Wextra -Wpedantic)
  if(PALCO_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()

add_executable(palco_play tools/play.cpp)
target_link_libraries(palco_play PRIVATE palco_io)

add_executable(palco_render tools/render.cpp)
target_link_libraries(palco_render PRIVATE palco_io)

enable_testing()
add_executable(palco_tests tests/engine_tests.cpp)
target_link_libraries(palco_tests PRIVATE palco_core Threads::Threads)
add_test(NAME palco_tests COMMAND palco_tests)
