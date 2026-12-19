cmake_minimum_required(VERSION 3.20)


if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_MAKE_PROGRAM AND NOT EXISTS "${CMAKE_MAKE_PROGRAM}")
    find_program(Z_NINJA_EXECUTABLE NAMES ninja ninja-build)
    if(Z_NINJA_EXECUTABLE)
        set(CMAKE_MAKE_PROGRAM "${Z_NINJA_EXECUTABLE}" CACHE FILEPATH "Ninja executable" FORCE)
    else()
        message(FATAL_ERROR "Ninja was not found. Install Ninja or reconfigure with another CMake generator.")
    endif()
endif()

project(z VERSION 1.1.28 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(Platform)

include(Dependencies)

# Keep region detection available without OpenCV DNN.
find_package(OpenCV QUIET COMPONENTS core dnn imgproc)
# OpenCV 5 moved contour geometry and feature tracking into separate modules.
if(OpenCV_FOUND AND TARGET opencv_geometry)
    list(APPEND OpenCV_LIBS opencv_geometry)
endif()
if(OpenCV_FOUND AND TARGET opencv_features)
    list(APPEND OpenCV_LIBS opencv_features)
endif()

set(Z_SOURCES
    src/main.cpp
    src/core/keyframe.cpp
    src/core/maskpath.cpp
    src/core/logging_platform.cpp
    src/core/project.cpp
    src/core/appstate.cpp
    src/core/recovery.cpp
    src/core/shortcutmanager.cpp
    src/core/audiotimeline.cpp
    src/core/timelineedit.cpp
    src/core/edl.cpp
    src/core/autoduck.cpp
    src/media/mediaimporter.cpp
    src/media/mediaexporter.cpp
    src/media/exportencoder.cpp
    src/media/datamoshtransition.cpp
    src/engine/pluginmanager.cpp
    src/engine/videodecoder.cpp
    src/engine/colourspace.cpp
    src/engine/cpueffects.cpp
    src/engine/detector.cpp
    src/engine/yolomodel.cpp
    src/engine/detectionworker.cpp
    src/engine/videoengine.cpp
    src/engine/previewdecode.cpp
    src/engine/audioengine.cpp
    src/engine/audiosource.cpp
    src/engine/audiovoice.cpp
    src/engine/waveformcache.cpp
    src/engine/thumbnailcache.cpp
    src/engine/generators.cpp
    src/engine/scenedetect.cpp
    src/engine/stabilizer.cpp
    src/engine/lut.cpp
    src/engine/loudness.cpp
    src/engine/audiofx.cpp
    src/engine/glwidget.cpp
    src/engine/maskgenerator.cpp
    src/engine/shaders.cpp
    src/ui/mainwindow.cpp
    src/ui/mainwindow_detection.cpp
    src/ui/mainwindow_docks.cpp
    src/ui/mainwindow_masks.cpp
    src/ui/mainwindow_editing.cpp
    src/ui/mainwindow_effectstack.cpp
    src/ui/mainwindow_compositing.cpp
    src/ui/mainwindow_prerender.cpp
    src/ui/mainwindow_media.cpp
    src/ui/mainwindow_import.cpp
    src/ui/mainwindow_project.cpp
    src/ui/mainwindow_selection.cpp
    src/ui/vector_icons.cpp
    src/ui/components/timeline.cpp
    src/ui/components/programmonitor.cpp
    src/ui/components/motionpanel.cpp
    src/ui/components/generatorpanel.cpp
    src/ui/components/audiomixerpanel.cpp
    src/ui/components/sourcemonitor.cpp
    src/ui/components/transformoverlay.cpp
    src/ui/components/scopespanel.cpp
    src/ui/components/inspector.cpp
    src/ui/components/effectsbrowser.cpp
    src/ui/components/mediapool.cpp
    src/ui/components/trackcontrol.cpp
    src/ui/preferencesdialog.cpp
    src/ui/exportdialog.cpp
    src/ui/thememanager.cpp
    src/ui/mainwindow_workspace.cpp
    src/ui/launchscreen.cpp
)

set(Z_HEADERS
    src/core/logging.h
    src/core/keyframe.h
    src/core/maskpath.h
    src/core/project.h
    src/core/appstate.h
    src/core/recovery.h
    src/core/shortcutmanager.h
    src/core/audiotimeline.h
    src/core/clipenvelope.h
    src/core/cliptime.h
    src/core/cliptransform.h
    src/core/timelineedit.h
    src/core/edl.h
    src/core/autoduck.h
    src/core/silence.h
    src/core/audiotransitions.h
    src/media/mediaimporter.h
    src/media/mediaexporter.h
    src/media/exportencoder.h
    src/media/ffmpegprocess.h
    src/media/datamoshtransition.h
    src/engine/pluginmanager.h
    src/engine/renderbackend.h
    src/engine/previewpacing.h
    src/engine/videoframe.h
    src/engine/videodecoder.h
    src/engine/colourspace.h
    src/engine/cpueffects.h
    src/engine/detector.h
    src/engine/yolomodel.h
    src/engine/detectionworker.h
    src/engine/videoengine.h
    src/engine/audioengine.h
    src/engine/audiosource.h
    src/engine/audiovoice.h
    src/engine/waveformcache.h
    src/engine/thumbnailcache.h
    src/engine/generators.h
    src/engine/scenedetect.h
    src/engine/stabilizer.h
    src/engine/lut.h
    src/engine/ffmpeglock.h
    src/engine/loudness.h
    src/engine/audiofx.h
    src/core/audioeffects.h
    src/engine/glwidget.h
    src/engine/maskgenerator.h
    src/engine/compositing.h
    src/engine/shaders.h
    src/ui/mainwindow.h
    src/ui/vector_icons.h
    src/ui/preferencesdialog.h
    src/ui/dialoglayout.h
    src/ui/editorcontrols.h
    src/ui/thememanager.h
    src/ui/launchscreen.h
    src/ui/components/timeline.h
    src/ui/components/programmonitor.h
    src/ui/components/motionpanel.h
    src/ui/components/generatorpanel.h
    src/ui/components/audiomixerpanel.h
    src/ui/components/sourcemonitor.h
    src/ui/components/transformoverlay.h
    src/ui/components/scopespanel.h
    src/ui/components/inspector.h
    src/ui/components/effectsbrowser.h
    src/ui/components/mediapool.h
    src/ui/components/trackcontrol.h
)

if(APPLE)
    add_executable(z MACOSX_BUNDLE ${Z_SOURCES} ${Z_HEADERS})
else()
    add_executable(z ${Z_SOURCES} ${Z_HEADERS})
endif()

target_include_directories(z PRIVATE src)
target_compile_definitions(z PRIVATE Z_APP_VERSION="${PROJECT_VERSION}")

# Windowed release builds still log to disk.
option(Z_DEVELOPER_BUILD "Developer build: show a console window with logs" ON)
if(Z_DEVELOPER_BUILD)
    target_compile_definitions(z PRIVATE Z_DEVELOPER_BUILD=1)
elseif(WIN32)
    set_target_properties(z PROPERTIES WIN32_EXECUTABLE ON)
endif()

# Keep labels out of the numeric version used for update checks.
set(Z_BUILD_LABEL "" CACHE STRING "Build label shown next to the version; empty for releases")
if(Z_BUILD_LABEL)
    target_compile_definitions(z PRIVATE Z_BUILD_LABEL="${Z_BUILD_LABEL}")
endif()

include(CompilerOptions)

# Private lossless frame store. Use Qt compression on systems without zstd.
add_library(z_stack_preview STATIC src/engine/stackpreview.cpp src/engine/stackpreview.h)
target_include_directories(z_stack_preview PUBLIC src)
target_link_libraries(z_stack_preview PUBLIC Qt6::Core Qt6::Gui)
pkg_check_modules(STACK_ZSTD QUIET IMPORTED_TARGET libzstd)
if(TARGET PkgConfig::STACK_ZSTD)
    target_compile_definitions(z_stack_preview PRIVATE Z_STACK_ZSTD=1)
    target_link_libraries(z_stack_preview PRIVATE PkgConfig::STACK_ZSTD)
endif()

target_link_libraries(z PRIVATE
    z_stack_preview
    Qt6::Core
    Qt6::Widgets
    Qt6::Gui
    Qt6::Network
    Qt6::OpenGL
    Qt6::OpenGLWidgets
    OpenGL::GL
    PkgConfig::AVFORMAT
    PkgConfig::AVCODEC
    PkgConfig::AVUTIL
    PkgConfig::SWSCALE
    PkgConfig::SWRESAMPLE
    PkgConfig::PORTAUDIO
    ${Z_SQLITE_TARGET}
)

if(OpenCV_FOUND)
    target_include_directories(z PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(z PRIVATE ${OpenCV_LIBS})
    target_compile_definitions(z PRIVATE Z_HAS_OPENCV_DNN=1)
endif()

if(APPLE)
    target_link_libraries(z PRIVATE "-framework OpenGL" "-framework Cocoa")
elseif(UNIX AND NOT APPLE)
    target_link_libraries(z PRIVATE GL)
endif()

set_target_properties(z PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# A source build needs the same effect library as the installed editor,
# including when a shader changes without relinking the C++ executable.
function(z_stage_plugins bundle target)
    if(CMAKE_VERSION VERSION_LESS 3.26)
        set(copy_command copy_directory)
    else()
        set(copy_command copy_directory_if_different)
    endif()
    add_custom_target(${bundle}
        COMMAND ${CMAKE_COMMAND} -E ${copy_command}
            "${CMAKE_SOURCE_DIR}/plugins" "$<TARGET_FILE_DIR:${target}>/plugins"
        COMMENT "Staging Z shader library for ${target}"
        VERBATIM)
    add_dependencies(${target} ${bundle})
endfunction()
z_stage_plugins(z_app_plugins z)

# Packaging builds disable test and benchmark targets.
option(Z_BUILD_TESTS "Build the unit tests, editor tests and benchmarks" ON)
if(Z_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()

if(WIN32 AND OpenCV_FOUND AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "[Aa][Rr][Mm]")
    option(Z_DIRECTML "Enable ONNX Runtime DirectML for Windows x64 YOLO" ON)
    if(Z_DIRECTML)
        include(DirectML)
    endif()
endif()
