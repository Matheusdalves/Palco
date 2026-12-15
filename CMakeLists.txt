cmake_minimum_required(VERSION 3.20)
# Mac: roda do macOS 11 em diante; iPad/iPhone: iOS 15 (precisa vir antes do project()).
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(CMAKE_OSX_DEPLOYMENT_TARGET "15.0" CACHE STRING "Versão mínima do iOS")
else()
  set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Versão mínima do macOS")
endif()
project(palco_engine LANGUAGES C CXX)

# iPad/iPhone (CMAKE_SYSTEM_NAME=iOS, gerador Xcode) e Android (Gradle, mobile/android): só o motor
# e o app (alvo palco_tester no iOS, biblioteca "palco" no Android); sem as ferramentas de linha de comando.
if(IOS OR ANDROID)
  set(PALCO_MOBILE ON)
else()
  set(PALCO_MOBILE OFF)
endif()

# Versão do Palco (instalador do Windows, Info.plist do Mac). Ex.: -DPALCO_VERSION=38.0.1
set(PALCO_VERSION "38.0.0" CACHE STRING "Versão do Palco (X.Y.Z)")
# Build para distribuir (instalador / .dmg): sem otimizações só do processador desta máquina.
option(PALCO_DIST "Build para distribuir em outras máquinas" OFF)
# Interface com GLFW + OpenGL 3 (no Mac é sempre assim; no Windows só para testar o port).
option(PALCO_UI_GLFW "Interface com GLFW + OpenGL em vez de Win32 + DirectX 11" OFF)
if((APPLE OR (UNIX AND NOT WIN32)) AND NOT PALCO_MOBILE)
  set(PALCO_UI_GLFW ON CACHE BOOL "" FORCE)
endif()
# Modelo do whisper (ggml-base-q5_1.bin) a copiar para dentro do Palco.app (opcional).
set(PALCO_WHISPER_MODEL "" CACHE FILEPATH "Modelo de voz para embutir no bundle do Mac")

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
if(IOS)
  enable_language(OBJC)
  add_library(miniaudio STATIC src/miniaudio_impl_ios.m)
else()
  add_library(miniaudio STATIC src/miniaudio_impl.c)
endif()
target_include_directories(miniaudio PUBLIC third_party/miniaudio)
target_link_libraries(miniaudio PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX AND NOT APPLE)
  target_link_libraries(miniaudio PUBLIC m)
endif()
if(IOS)
  # No iOS o miniaudio é Objective-C (AVAudioSession) e liga os frameworks direto (exigência da Apple).
  target_compile_options(miniaudio PRIVATE -fobjc-arc)
  target_compile_definitions(miniaudio PUBLIC MA_NO_RUNTIME_LINKING)
  target_link_libraries(miniaudio PUBLIC "-framework Foundation" "-framework AVFoundation" "-framework CoreAudio" "-framework AudioToolbox" "-framework CoreFoundation")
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
# No celular fica desligado por enquanto (pesado; as seções chegam prontas do computador).
if(PALCO_MOBILE)
  option(PALCO_SPEECH "Entender as falas da guia com whisper.cpp" OFF)
else()
  option(PALCO_SPEECH "Entender as falas da guia com whisper.cpp" ON)
endif()
if(PALCO_SPEECH)
  set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
  if(CMAKE_CROSSCOMPILING OR PALCO_DIST)
    set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
  endif()
  if(PALCO_DIST AND CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64|x64" AND NOT APPLE)
    # qualquer PC de 2013 em diante (Haswell / AVX2)
    foreach(o GGML_AVX GGML_AVX2 GGML_FMA GGML_F16C)
      set(${o} ON CACHE BOOL "" FORCE)
    endforeach()
  endif()
  if(APPLE)
    set(GGML_METAL OFF CACHE BOOL "" FORCE)  # só CPU (Accelerate): nada de shader do Metal no bundle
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
if(PALCO_MOBILE)
  target_compile_definitions(rtmidi PUBLIC __RTMIDI_DUMMY__)  # MIDI do celular: Core MIDI / Android MIDI (etapa 2)
elseif(WIN32)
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

set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
set(IMGUI_CORE ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp)
set(PALCO_RES ${CMAKE_CURRENT_SOURCE_DIR}/resources)
set(TESTER_MOBILE tools/tester/TesterApp.cpp tools/tester/Theme.cpp tools/tester/Platform_mobile.cpp)

if(IOS)
  # iPad e iPhone: TesterApp desenhado com Metal (tools/tester/main_ios.mm).
  enable_language(OBJCXX)
  add_library(imgui STATIC ${IMGUI_CORE} ${IMGUI_DIR}/backends/imgui_impl_metal.mm)
  target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
  target_compile_options(imgui PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(imgui PUBLIC "-framework Metal" "-framework MetalKit" "-framework QuartzCore")
  file(GLOB PALCO_FONTS ${PALCO_RES}/fonts/*)
  set_source_files_properties(${PALCO_FONTS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/fonts)
  add_executable(palco_tester MACOSX_BUNDLE tools/tester/main_ios.mm ${TESTER_MOBILE} ${PALCO_FONTS})
  target_compile_options(palco_tester PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_compile_definitions(palco_tester PRIVATE PALCO_IOS)
  target_link_libraries(palco_tester PRIVATE palco_io rtmidi imgui
    "-framework UIKit" "-framework Metal" "-framework MetalKit" "-framework AVFoundation" "-framework UniformTypeIdentifiers" "-framework CoreFoundation")
  set_target_properties(palco_tester PROPERTIES
    OUTPUT_NAME "Palco"
    MACOSX_BUNDLE_INFO_PLIST ${PALCO_RES}/ios/Info.plist.in
    MACOSX_BUNDLE_BUNDLE_NAME "Palco"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.palco.app"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PALCO_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PALCO_VERSION}"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.palco.app"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "15.0"
    XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC "YES")
  return()
elseif(ANDROID)
  # Android: biblioteca libpalco.so carregada pela PalcoActivity (NativeActivity); OpenGL ES 3.
  add_library(imgui STATIC ${IMGUI_CORE} ${IMGUI_DIR}/backends/imgui_impl_android.cpp ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
  target_compile_definitions(imgui PUBLIC IMGUI_IMPL_OPENGL_ES3)
  target_link_libraries(imgui PUBLIC android EGL GLESv3 log)
  add_library(native_app_glue STATIC ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
  target_include_directories(native_app_glue PUBLIC ${ANDROID_NDK}/sources/android/native_app_glue)
  add_library(palco SHARED tools/tester/main_android.cpp ${TESTER_MOBILE})
  target_compile_definitions(palco PRIVATE PALCO_ANDROID)
  target_link_options(palco PRIVATE "-u" "ANativeActivity_onCreate")
  target_link_libraries(palco PRIVATE palco_io rtmidi imgui native_app_glue android log EGL GLESv3)
  return()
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

# O app (palco_tester): Dear ImGui com Win32 + DirectX 11 (Windows) ou GLFW + OpenGL 3 (Mac; Windows com PALCO_UI_GLFW).
set(TESTER_COMMON tools/tester/TesterApp.cpp tools/tester/Theme.cpp tools/tester/Platform.cpp)

if(WIN32 AND NOT PALCO_UI_GLFW)
  add_library(imgui STATIC ${IMGUI_CORE} ${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
  target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
  target_link_libraries(imgui PUBLIC d3d11 d3dcompiler dxgi dwmapi)
  add_executable(palco_tester WIN32 tools/tester/main_win32.cpp ${TESTER_COMMON} tools/tester/res/palco.rc)
  target_link_libraries(palco_tester PRIVATE palco_io rtmidi imgui ole32 shell32 uuid)
  if(MINGW)
    target_link_options(palco_tester PRIVATE -static -municode)
  elseif(MSVC)
    target_link_options(palco_tester PRIVATE /MAP)  # mapa de endereços: acha a função de um endereço de falha
  endif()
elseif(PALCO_UI_GLFW)
  include(FetchContent)
  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(glfw GIT_REPOSITORY https://github.com/glfw/glfw.git GIT_TAG 3.4 GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(glfw)
  find_package(OpenGL REQUIRED)

  add_library(imgui STATIC ${IMGUI_CORE} ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
  target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
  target_link_libraries(imgui PUBLIC glfw OpenGL::GL)
  if(APPLE)
    target_compile_definitions(imgui PUBLIC GL_SILENCE_DEPRECATION)
  endif()

  set(MAC_RES "")
  if(APPLE)
    # Recursos dentro do Palco.app/Contents/Resources (fontes, logo, ícone e, se houver, o modelo de voz).
    file(GLOB PALCO_FONTS ${PALCO_RES}/fonts/*)
    set(MAC_RES ${PALCO_RES}/mac/Palco.icns ${CMAKE_CURRENT_SOURCE_DIR}/tools/tester/res/palco-icon-256.png)
    set_source_files_properties(${MAC_RES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties(${PALCO_FONTS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/fonts)
    list(APPEND MAC_RES ${PALCO_FONTS})
    if(PALCO_WHISPER_MODEL AND EXISTS "${PALCO_WHISPER_MODEL}")
      set_source_files_properties(${PALCO_WHISPER_MODEL} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/modelos)
      list(APPEND MAC_RES ${PALCO_WHISPER_MODEL})
    endif()
  endif()
  add_executable(palco_tester WIN32 MACOSX_BUNDLE tools/tester/main_glfw.cpp ${TESTER_COMMON} ${MAC_RES})
  target_include_directories(palco_tester PRIVATE third_party/stb)
  target_link_libraries(palco_tester PRIVATE palco_io rtmidi imgui)
  if(WIN32)
    target_link_libraries(palco_tester PRIVATE ole32 shell32 uuid)
    # fontes livres e logo ao lado do .exe (o build GLFW não tem o recurso .rc)
    add_custom_command(TARGET palco_tester POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${PALCO_RES}/fonts $<TARGET_FILE_DIR:palco_tester>/fonts
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/tools/tester/res/palco-icon-256.png $<TARGET_FILE_DIR:palco_tester>/)
  endif()
  if(APPLE)
    target_link_libraries(palco_tester PRIVATE "-framework CoreFoundation")
    set_target_properties(palco_tester PROPERTIES
      OUTPUT_NAME "Palco"
      MACOSX_BUNDLE_INFO_PLIST ${PALCO_RES}/mac/Info.plist.in
      MACOSX_BUNDLE_BUNDLE_NAME "Palco"
      MACOSX_BUNDLE_GUI_IDENTIFIER "com.palco.app"
      MACOSX_BUNDLE_BUNDLE_VERSION "${PALCO_VERSION}"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "${PALCO_VERSION}"
      MACOSX_BUNDLE_ICON_FILE "Palco.icns")
  endif()
endif()

enable_testing()
add_executable(palco_tests tests/engine_tests.cpp)
target_link_libraries(palco_tests PRIVATE palco_core Threads::Threads)
add_test(NAME palco_tests COMMAND palco_tests)

add_executable(palco_import_tests tests/import_tests.cpp)
target_link_libraries(palco_import_tests PRIVATE palco_io Threads::Threads)
add_test(NAME palco_import_tests COMMAND palco_import_tests)
