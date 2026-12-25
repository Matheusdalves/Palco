cmake_minimum_required(VERSION 3.20)
# Mac: roda do macOS 11 em diante (precisa vir antes do project()).
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Versão mínima do macOS")
project(palco_engine LANGUAGES C CXX)

# Versão do Palco (instalador do Windows, Info.plist do Mac, aviso de atualização). É a linha abaixo, sempre.
# Não é mais variável de cache: uma pasta build antiga guardava a versão velha e o app novo se achava
# desatualizado ("Versão X disponível" para a própria X). Só o CI de tag troca: -DPALCO_VERSION_CI=38.0.1
set(PALCO_VERSION_ARQUIVO "38.3.6")
if(PALCO_VERSION_CI)
  set(PALCO_VERSION "${PALCO_VERSION_CI}")
else()
  set(PALCO_VERSION "${PALCO_VERSION_ARQUIVO}")
endif()
string(REGEX MATCHALL "[0-9]+" _pv "${PALCO_VERSION}")
list(APPEND _pv 0 0 0)
list(GET _pv 0 _pv0)
list(GET _pv 1 _pv1)
list(GET _pv 2 _pv2)
set(PALCO_VERSION_RC "${_pv0},${_pv1},${_pv2},0")  # para o recurso de versão do .exe
# A versão entra no programa por um cabeçalho gerado (não por -D com aspas, que o MSVC pode perder).
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/tools/tester/PalcoVersion.h.in ${CMAKE_BINARY_DIR}/generated/PalcoVersion.h @ONLY)
# Build para distribuir (instalador / .dmg): sem otimizações só do processador desta máquina.
option(PALCO_DIST "Build para distribuir em outras máquinas" OFF)
# Interface com GLFW + OpenGL 3 (no Mac é sempre assim; no Windows só para testar o port).
option(PALCO_UI_GLFW "Interface com GLFW + OpenGL em vez de Win32 + DirectX 11" OFF)
if(APPLE OR (UNIX AND NOT WIN32))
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

add_library(palco_io STATIC src/AbletonSet.cpp src/SongLoader.cpp src/AudioFile.cpp src/CountVoice.cpp src/Prefetcher.cpp src/Speech.cpp src/AsioHost.cpp)
target_link_libraries(palco_io PUBLIC palco_core miniaudio)
if(WIN32)
  target_link_libraries(palco_io PUBLIC ole32 advapi32)  # ASIO (COM + registro)
endif()

# Reconhecimento de voz offline (whisper.cpp) para entender as falas da guia.
option(PALCO_SPEECH "Entender as falas da guia com whisper.cpp" ON)
if(PALCO_SPEECH)
  set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(GGML_OPENMP OFF CACHE BOOL "" FORCE)
  if(CMAKE_CROSSCOMPILING OR PALCO_DIST)
    set(GGML_NATIVE OFF CACHE BOOL "" FORCE)
  endif()
  set(_palco_x86 OFF)
  set(_palco_mac_intel OFF)
  if(APPLE)
    if(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64" OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64"))
      set(_palco_mac_intel ON)
    endif()
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "AMD64|x86_64|x64")
    set(_palco_x86 ON)
  endif()
  if(PALCO_DIST AND _palco_x86)
    # qualquer PC de 2013 em diante (Haswell / AVX2)
    foreach(o GGML_AVX GGML_AVX2 GGML_FMA GGML_F16C)
      set(${o} ON CACHE BOOL "" FORCE)
    endforeach()
  endif()
  if(PALCO_DIST AND _palco_mac_intel)
    # Mac Intel (fatia x86_64 do universal): sem isto o whisper roda só com SSE e a preparação
    # da música demora várias vezes mais. O macOS 11 ainda roda em Macs de 2012 (Ivy Bridge),
    # que têm AVX e F16C mas NÃO AVX2/FMA: ligar só o que todos eles têm, para não fechar o app.
    foreach(o GGML_AVX GGML_F16C)
      set(${o} ON CACHE BOOL "" FORCE)
    endforeach()
    foreach(o GGML_AVX2 GGML_FMA GGML_BMI2)
      set(${o} OFF CACHE BOOL "" FORCE)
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

# Licença do Palco: confere a licença assinada (Ed25519, Monocypher) sem internet.
add_library(palco_license STATIC src/License.cpp third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c)
target_include_directories(palco_license PUBLIC include third_party/monocypher)
# Nuvem do Palco (login e licença). Com os dois preenchidos, o app passa a EXIGIR a licença
# (login na 1ª abertura). Vazios: o app abre livre e a conta é opcional (aba Ajuda).
#   PALCO_NUVEM_URL     ex.: https://palco-nuvem.<conta>.workers.dev
#   PALCO_LICENCA_CHAVE chave pública Ed25519 em hex (64 dígitos), impressa por cloud/scripts/gerar-chave.mjs
set(PALCO_NUVEM_URL "" CACHE STRING "Endereço da Nuvem do Palco")
set(PALCO_LICENCA_CHAVE "" CACHE STRING "Chave pública da licença (hex)")
if(PALCO_NUVEM_URL AND PALCO_LICENCA_CHAVE)
  set(PALCO_EXIGIR_LICENCA_PADRAO ON)
else()
  set(PALCO_EXIGIR_LICENCA_PADRAO OFF)
endif()
option(PALCO_EXIGIR_LICENCA "O app só abre com licença válida" ${PALCO_EXIGIR_LICENCA_PADRAO})
if(PALCO_EXIGIR_LICENCA AND NOT (PALCO_NUVEM_URL AND PALCO_LICENCA_CHAVE))
  message(FATAL_ERROR "PALCO_EXIGIR_LICENCA precisa de PALCO_NUVEM_URL e PALCO_LICENCA_CHAVE")
endif()
message(STATUS "Licença: ${PALCO_EXIGIR_LICENCA} (nuvem: '${PALCO_NUVEM_URL}')")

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
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
set(IMGUI_CORE ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp)
# RemoteServer: controle pelo celular (página na rede local); qrcodegen desenha o código QR.
set(TESTER_COMMON tools/tester/TesterApp.cpp tools/tester/Theme.cpp tools/tester/Platform.cpp tools/tester/RemoteServer.cpp tools/tester/Updater.cpp
    tools/tester/Account.cpp
    third_party/qrcodegen/qrcodegen.cpp)
set(PALCO_RES ${CMAKE_CURRENT_SOURCE_DIR}/resources)

if(WIN32 AND NOT PALCO_UI_GLFW)
  add_library(imgui STATIC ${IMGUI_CORE} ${IMGUI_DIR}/backends/imgui_impl_win32.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp)
  target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
  target_link_libraries(imgui PUBLIC d3d11 d3dcompiler dxgi dwmapi)
  add_executable(palco_tester WIN32 tools/tester/main_win32.cpp ${TESTER_COMMON} tools/tester/res/palco.rc)
  target_link_libraries(palco_tester PRIVATE palco_io rtmidi imgui ole32 shell32 uuid ws2_32 winhttp)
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
    target_link_libraries(palco_tester PRIVATE ole32 shell32 uuid ws2_32 winhttp)
    # fontes livres e logo ao lado do .exe (o build GLFW não tem o recurso .rc)
    add_custom_command(TARGET palco_tester POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${PALCO_RES}/fonts $<TARGET_FILE_DIR:palco_tester>/fonts
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/tools/tester/res/palco-icon-256.png $<TARGET_FILE_DIR:palco_tester>/)
  endif()
  if(APPLE)
    target_link_libraries(palco_tester PRIVATE "-framework CoreFoundation" "-framework Cocoa")
    # janela nativa de escolher pasta: compila como C++ com -x objective-c++ (enable_language(OBJCXX) faria o GLFW compilar seus .m como C++)
    set_source_files_properties(tools/tester/PlatformMac.mm PROPERTIES LANGUAGE CXX COMPILE_FLAGS "-x objective-c++")
    target_sources(palco_tester PRIVATE tools/tester/PlatformMac.mm)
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
if(TARGET palco_tester)
  target_include_directories(palco_tester PRIVATE third_party/qrcodegen ${CMAKE_BINARY_DIR}/generated)
  target_link_libraries(palco_tester PRIVATE palco_license)
  if(WIN32)
    target_link_libraries(palco_tester PRIVATE winhttp)
  endif()
  target_compile_definitions(palco_tester PRIVATE PALCO_NUVEM_URL="${PALCO_NUVEM_URL}" PALCO_LICENCA_CHAVE="${PALCO_LICENCA_CHAVE}"
                             PALCO_EXIGIR_LICENCA=$<BOOL:${PALCO_EXIGIR_LICENCA}>)
endif()

# Teste do aviso de atualização (comparar versões e ler a Release do GitHub; sem rede).
add_executable(palco_update_tests tests/update_tests.cpp tools/tester/Updater.cpp)
target_include_directories(palco_update_tests PRIVATE tools/tester)
target_include_directories(palco_update_tests PRIVATE ${CMAKE_BINARY_DIR}/generated)
if(WIN32)
  target_link_libraries(palco_update_tests PRIVATE winhttp shell32)
endif()
add_test(NAME palco_update_tests COMMAND palco_update_tests)

enable_testing()
add_executable(palco_tests tests/engine_tests.cpp)
target_link_libraries(palco_tests PRIVATE palco_core Threads::Threads)
add_test(NAME palco_tests COMMAND palco_tests)

add_executable(palco_license_tests tests/license_tests.cpp)
target_link_libraries(palco_license_tests PRIVATE palco_license)
add_test(NAME palco_license_tests COMMAND palco_license_tests)

add_executable(palco_import_tests tests/import_tests.cpp)
target_link_libraries(palco_import_tests PRIVATE palco_io Threads::Threads)
add_test(NAME palco_import_tests COMMAND palco_import_tests)
