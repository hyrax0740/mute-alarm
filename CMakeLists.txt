cmake_minimum_required(VERSION 3.22)
project(mute-alarm VERSION 0.1.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static runtime: the plugin is one DLL that needs nothing else installed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_COMPILE_WARNING_AS_ERROR ON)
add_compile_options(/W4 /utf-8 /permissive- /guard:cf)

add_library(detector STATIC src/detector.cpp src/detector.hpp)

enable_testing()
add_executable(test_detector tests/test_detector.cpp)
target_link_libraries(test_detector PRIVATE detector)
add_test(NAME detector COMMAND test_detector)

add_executable(test_player tests/test_player.cpp src/audio_win.cpp src/audio_win.hpp)
set(MEDIA_LIBS ole32 mfplat mfreadwrite mfuuid delayimp)
target_link_libraries(test_player PRIVATE ${MEDIA_LIBS})
target_link_options(test_player PRIVATE /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll)
add_test(NAME player COMMAND test_player "${CMAKE_SOURCE_DIR}/data/alarm.mp3")

set(DEPS "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "Folder filled by scripts/fetch-deps.ps1")
if(NOT EXISTS "${DEPS}/lib/obs.lib")
  message(FATAL_ERROR "Run scripts/fetch-deps.ps1 first: ${DEPS}/lib/obs.lib is missing")
endif()

add_library(mute-alarm MODULE src/plugin.cpp src/audio_win.cpp src/audio_win.hpp)
target_compile_definitions(mute-alarm PRIVATE MUTE_ALARM_VERSION="${PROJECT_VERSION}" UNICODE _UNICODE NOMINMAX)
target_include_directories(mute-alarm SYSTEM PRIVATE "${DEPS}/obs-src/libobs" "${DEPS}/obs-src/frontend/api"
  "${DEPS}/include")
target_link_libraries(mute-alarm PRIVATE detector ${MEDIA_LIBS} "${DEPS}/lib/obs.lib" "${DEPS}/lib/obs-frontend-api.lib")
target_link_options(mute-alarm PRIVATE /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll /guard:cf
  /PDBALTPATH:%_PDB%)

# The folder that goes into C:\ProgramData\obs-studio\plugins
install(TARGETS mute-alarm LIBRARY DESTINATION mute-alarm)
install(DIRECTORY data DESTINATION mute-alarm)
install(FILES LICENSE README.md DESTINATION mute-alarm)
install(FILES docs/settings.png DESTINATION mute-alarm/docs)

# Helper for the tests in a real OBS, see tests/in_obs.py
add_executable(audiotool EXCLUDE_FROM_ALL tools/audiotool.cpp src/audio_win.cpp src/audio_win.hpp)
target_compile_definitions(audiotool PRIVATE NOMINMAX)
target_link_libraries(audiotool PRIVATE detector ${MEDIA_LIBS} psapi)
target_link_options(audiotool PRIVATE /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll)
