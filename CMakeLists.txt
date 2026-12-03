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
# Runtime do C++ embutido nos .exe: roda em qualquer Windows sem instalar o VC++ Redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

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
add_library(palco_core STATIC src/Engine.cpp src/PadSynth.cpp src/MidiControl.cpp src/Import.cpp src/InterfaceProfile.cpp src/DeviceLink.cpp src/Medley.cpp)
target_include_directories(palco_core PUBLIC include)
# Mudança de tom: signalsmith-stretch + signalsmith-linear (MIT, só headers).
target_include_directories(palco_core PRIVATE third_party/signalsmith-stretch/include third_party/signalsmith-linear/include)
if(MSVC)
  target_compile_options(palco_core PRIVATE /bigobj)
endif()

add_library(palco_io STATIC src/AbletonSet.cpp src/SongLoader.cpp src/AudioFile.cpp src/Prefetcher.cpp src/Speech.cpp)
target_link_libraries(palco_io PUBLIC palco_core miniaudio)

# Reconhecimento de voz offline (whisper.cpp) para entender as falas da guia.
option(PALCO_SPEECH "Entender as falas da guia com whisper.cpp" ON)
if(PALCO_SPEECH)
  set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
  if(CMAKE_CROSSCOMPILING)
    set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
  endif()
  add_subdirectory(third_party/whisper.cpp EXCLUDE_FROM_ALL)
  if(MINGW)
    # Cabeçalhos do mingw não têm THREAD_POWER_THROTTLING_STATE (só afeta o teste cruzado).
    target_compile_options(ggml-cpu PRIVATE -U_WIN32_WINNT -D_WIN32_WINNT=0x0601)
  endif()
  target_link_libraries(palco_io PRIVATE whisper)
  target_compile_definitions(palco_io PRIVATE PALCO_HAS_SPEECH)
endif()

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

# Programa de teste com janela (Windows por enquanto): Dear ImGui + DirectX 11.
if(WIN32)
  add_library(imgui STATIC
    third_party/imgui/imgui.cpp third_party/imgui/imgui_draw.cpp third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp third_party/imgui/backends/imgui_impl_win32.cpp
    third_party/imgui/backends/imgui_impl_dx11.cpp)
  target_include_directories(imgui PUBLIC third_party/imgui third_party/imgui/backends)
  target_link_libraries(imgui PUBLIC d3d11 d3dcompiler dxgi dwmapi)
  add_executable(palco_tester WIN32 tools/tester/main_win32.cpp tools/tester/TesterApp.cpp tools/tester/Theme.cpp tools/tester/res/palco.rc)
  target_link_libraries(palco_tester PRIVATE palco_io rtmidi imgui ole32 shell32 uuid)
  if(MINGW)
    target_link_options(palco_tester PRIVATE -static -municode)
  elseif(MSVC)
    target_link_options(palco_tester PRIVATE /MAP)  # mapa de endereços: acha a função de um endereço de falha
  endif()
endif()

enable_testing()
add_executable(palco_tests tests/engine_tests.cpp)
target_link_libraries(palco_tests PRIVATE palco_core Threads::Threads)
add_test(NAME palco_tests COMMAND palco_tests)

add_executable(palco_import_tests tests/import_tests.cpp)
target_link_libraries(palco_import_tests PRIVATE palco_io Threads::Threads)
add_test(NAME palco_import_tests COMMAND palco_import_tests)
