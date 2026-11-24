cmake_minimum_required(VERSION 3.20)
project(palco_engine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(MSVC)
  add_compile_options(/utf-8)  # fontes e textos em UTF-8 (acentos)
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
add_library(palco_core STATIC src/Engine.cpp src/MidiControl.cpp src/Import.cpp)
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

# RtMidi: entrada MIDI (WinMM no Windows, CoreMIDI no Mac, ALSA no Linux).
add_library(rtmidi STATIC third_party/rtmidi/RtMidi.cpp)
target_include_directories(rtmidi PUBLIC third_party/rtmidi)
if(WIN32)
  target_compile_definitions(rtmidi PUBLIC __WINDOWS_MM__)
  target_link_libraries(rtmidi PUBLIC winmm)
elseif(APPLE)
  target_compile_definitions(rtmidi PUBLIC __MACOSX_CORE__)
  target_link_libraries(rtmidi PUBLIC "-framework CoreMIDI" "-framework CoreAudio" "-framework CoreFoundation")
else()
  find_package(ALSA)
  if(ALSA_FOUND)
    target_compile_definitions(rtmidi PUBLIC __LINUX_ALSA__)
    target_link_libraries(rtmidi PUBLIC ALSA::ALSA Threads::Threads)
  else()
    message(STATUS "ALSA não encontrado: MIDI desativado neste build")
    target_compile_definitions(rtmidi PUBLIC __RTMIDI_DUMMY__)
  endif()
endif()

add_executable(palco_play tools/play.cpp)
target_link_libraries(palco_play PRIVATE palco_io rtmidi)

add_executable(palco_import tools/import.cpp)
target_link_libraries(palco_import PRIVATE palco_io)

add_executable(palco_render tools/render.cpp)
target_link_libraries(palco_render PRIVATE palco_io)

if(WIN32)
  target_link_libraries(palco_play PRIVATE shell32)
  target_link_libraries(palco_import PRIVATE shell32)
  target_link_libraries(palco_render PRIVATE shell32)
endif()

enable_testing()
add_executable(palco_tests tests/engine_tests.cpp)
target_link_libraries(palco_tests PRIVATE palco_core Threads::Threads)
add_test(NAME palco_tests COMMAND palco_tests)

add_executable(palco_import_tests tests/import_tests.cpp)
target_link_libraries(palco_import_tests PRIVATE palco_io Threads::Threads)
add_test(NAME palco_import_tests COMMAND palco_import_tests)
