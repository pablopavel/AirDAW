cmake_minimum_required(VERSION 3.16)
cmake_policy(SET CMP0091 NEW)
# macOS: runs on 10.15 (Catalina) and later; the release workflow builds one app for Intel and Apple silicon.
set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Oldest macOS to run on")
# Airwindows Consolidated is built against the static MSVC runtime; use it everywhere to avoid link mismatches.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(AirDAW VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Airwindows Consolidated (MIT) provides every Airwindows effect behind one registry API.
# It is compiled straight into AirDAW: no VST wrapper, no per-plugin DLLs.
add_subdirectory(third_party/airwin2rack EXCLUDE_FROM_ALL)
# The same Airwindows code can also be built as a separate library (AirwindowsFX.dll) that AirDAW loads instead
# of the built-in copy: the Plugins panel installs newer builds from the repo's releases (fxlib/, .github/workflows).
include(cmake/AirwindowsFxLib.cmake)
airdaw_airwin_build_id(${CMAKE_CURRENT_SOURCE_DIR}/third_party/airwin2rack AIRDAW_FXLIB_BUILD)

add_library(airdaw_core STATIC
  core/src/fx_host.cpp
  core/src/fxlib_api.cpp
  core/src/engine.cpp
  core/src/wav_io.cpp
  core/src/mapped_file.cpp
  core/src/disk_writer.cpp
  core/src/session.cpp
  core/src/work_pool.cpp
  core/src/render.cpp
  core/src/analysis.cpp
  core/src/resample.cpp core/src/automation.cpp core/src/drums.cpp)
find_package(Threads REQUIRED)
target_include_directories(airdaw_core PUBLIC core/include)
target_link_libraries(airdaw_core PUBLIC airwin-registry Threads::Threads)
target_compile_definitions(airdaw_core PRIVATE AIRDAW_FXLIB_BUILD="${AIRDAW_FXLIB_BUILD}")
airdaw_add_fxlib(${CMAKE_CURRENT_SOURCE_DIR} "${AIRDAW_FXLIB_BUILD}")

option(AIRDAW_BUILD_TESTS "Build headless engine tests" ON)
if(AIRDAW_BUILD_TESTS)
  add_executable(engine_tests tests/engine_tests.cpp)
  target_link_libraries(engine_tests PRIVATE airdaw_core ${CMAKE_DL_LIBS})
  add_dependencies(engine_tests airwindows_fxlib)  # the tests load the DLL and compare it with the built-in copy
  target_compile_definitions(engine_tests PRIVATE AIRDAW_FXLIB_PATH="$<TARGET_FILE:airwindows_fxlib>")
  # main() holds ~40 test engines (~34 KB each) in separate blocks; MSVC gives most their own stack
  # space, which overflows Windows' 1 MB default. Match the 8 MB Linux default.
  if(MSVC)
    target_link_options(engine_tests PRIVATE /STACK:8388608)
  endif()
endif()

# ---------------- GUI application (JUCE) ----------------
option(AIRDAW_BUILD_APP "Build the AirDAW application" ON)
set(AIRDAW_ASIO_SDK "" CACHE PATH "Path to the Steinberg ASIO SDK (GPLv3 option); enables ASIO on Windows")
if(AIRDAW_BUILD_APP)
  add_subdirectory(third_party/JUCE EXCLUDE_FROM_ALL)
  # Application icon (Windows .exe / taskbar / title bar). The PNGs are rendered by the app itself:
  #   AirDAW.exe --render-icon resources/icon      (drawing code: app/ui/AppIcon.cpp)
  set(AIRDAW_ICON_ARGS "")
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon/AirDAW-512.png" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon/AirDAW-32.png")
    set(AIRDAW_ICON_ARGS ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon/AirDAW-512.png" ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon/AirDAW-32.png")
  endif()
  juce_add_gui_app(AirDAW PRODUCT_NAME "AirDAW" COMPANY_NAME "trashmannightcrawler" ${AIRDAW_ICON_ARGS}
    BUNDLE_ID "com.airdaw.app"
    MICROPHONE_PERMISSION_ENABLED TRUE MICROPHONE_PERMISSION_TEXT "AirDAW records from your audio interface and microphone.")
  if(MSVC)
    # Release builds also write AirDAW.pdb (not shipped): it turns a crash report's "AirDAW.exe+0x..." lines into
    # function names and source lines. Same optimised code; the .pdb must come from the same build as the .exe.
    target_compile_options(AirDAW PRIVATE $<$<CONFIG:Release>:/Z7>)
    target_compile_options(airdaw_core PRIVATE $<$<CONFIG:Release>:/Z7>)
    target_link_options(AirDAW PRIVATE $<$<CONFIG:Release>:/DEBUG:FULL /OPT:REF /OPT:ICF /PDBALTPATH:AirDAW.pdb>)
  endif()
  # An error thrown in a UI callback (e.g. out of memory) is logged and reported instead of closing AirDAW.
  target_compile_definitions(AirDAW PRIVATE JUCE_CATCH_UNHANDLED_EXCEPTIONS=1)
  target_sources(AirDAW PRIVATE app/Main.cpp app/MainComponent.cpp app/MainComponent.h app/AudioBridge.h app/Platform.cpp app/ErrorLog.cpp app/Vst3Insert.h app/PluginWindow.h
    app/ui/Theme.cpp app/ui/Hardware.cpp app/ui/AirLookAndFeel.cpp app/ui/Widgets.cpp app/ui/Strip.cpp app/ui/Mixer.cpp app/ui/Deck.cpp
    app/ui/Overview.cpp app/ui/InsertPanel.cpp app/ui/DisplayPanel.cpp app/ui/TakesBar.cpp app/ui/AppIcon.cpp
    app/ui/tools/ToolSet.cpp app/ui/tools/Tools.cpp app/ui/tools/HitMeter.cpp app/midi/MidiControl.cpp app/ui/PluginsPanel.cpp
    app/Export.cpp app/MfEncoder.cpp app/ui/ExportDialog.cpp app/AutomationRecorder.cpp
    app/Import.cpp app/ui/ImportDialog.cpp app/SystemCapture.cpp
    app/ui/DrumMachine.cpp app/PluginCatalog.cpp)
  target_include_directories(AirDAW PRIVATE app)
  target_compile_definitions(AirDAW PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_MP3AUDIOFORMAT=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_VST=0 JUCE_PLUGINHOST_LADSPA=0 JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_AU=0 JUCE_APPLICATION_NAME_STRING="AirDAW" JUCE_APPLICATION_VERSION_STRING="0.1.0")
  if(WIN32)
    target_compile_definitions(AirDAW PRIVATE JUCE_WASAPI=1 JUCE_DIRECTSOUND=0)
    target_link_libraries(AirDAW PRIVATE mfplat mfreadwrite mfuuid)  # MP3 / AAC export (Media Foundation)
    if(AIRDAW_ASIO_SDK)
      target_compile_definitions(AirDAW PRIVATE JUCE_ASIO=1)
      target_include_directories(AirDAW PRIVATE "${AIRDAW_ASIO_SDK}/common")
    else()
      message(WARNING "AIRDAW_ASIO_SDK not set: building without ASIO (WASAPI only).")
    endif()
  elseif(UNIX AND NOT APPLE)
    find_package(ALSA QUIET)
    if(NOT ALSA_FOUND)
      message(WARNING "ALSA headers not found: building without ALSA/JACK (compile check only).")
      target_compile_definitions(AirDAW PRIVATE JUCE_ALSA=0 JUCE_JACK=0)
    endif()
  endif()
  target_link_libraries(AirDAW PRIVATE airdaw_core
    juce::juce_audio_basics juce::juce_audio_devices juce::juce_audio_processors juce::juce_audio_utils
    juce::juce_gui_basics juce::juce_events juce::juce_core juce::juce_cryptography
    juce::juce_recommended_config_flags)
endif()
