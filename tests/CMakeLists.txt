
enable_testing()

# The unit tests use assert(). Release flags define NDEBUG, which would turn
# every check into a no-op and let broken tests pass, so remove it here.
foreach(z_flag_var CMAKE_CXX_FLAGS_RELEASE CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL)
    string(REPLACE "-DNDEBUG" "" ${z_flag_var} "${${z_flag_var}}")
    string(REPLACE "/DNDEBUG" "" ${z_flag_var} "${${z_flag_var}}")
endforeach()

set(Z_WINDOWS_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/dist")

function(copy_runtime_dlls_to_target target_name)
    if(NOT WIN32)
        return()
    endif()

    if(EXISTS "${Z_WINDOWS_RUNTIME_DIR}")
        file(GLOB Z_RUNTIME_DLLS "${Z_WINDOWS_RUNTIME_DIR}/*.dll")
        foreach(runtime_dll IN LISTS Z_RUNTIME_DLLS)
            add_custom_command(TARGET ${target_name} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${runtime_dll}"
                    "$<TARGET_FILE_DIR:${target_name}>"
                VERBATIM
            )
        endforeach()
    endif()
endfunction()

add_executable(test_keyframe
    unit/test_keyframe.cpp
    ../src/core/keyframe.cpp
)
target_include_directories(test_keyframe PRIVATE ../src)
target_link_libraries(test_keyframe PRIVATE Qt6::Core)
copy_runtime_dlls_to_target(test_keyframe)
add_test(NAME KeyframeTests COMMAND test_keyframe)

add_executable(test_mediaimporter
    unit/test_mediaimporter.cpp
    ../src/media/mediaimporter.cpp
)
target_include_directories(test_mediaimporter PRIVATE ../src)
target_link_libraries(test_mediaimporter PRIVATE Qt6::Core Qt6::Widgets PkgConfig::AVFORMAT)
copy_runtime_dlls_to_target(test_mediaimporter)
add_test(NAME MediaImporterTests COMMAND test_mediaimporter)

add_executable(test_appstate
    unit/test_appstate.cpp
    ../src/core/appstate.cpp
    ../src/core/project.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/engine/pluginmanager.cpp
)
target_include_directories(test_appstate PRIVATE ../src)
target_link_libraries(test_appstate PRIVATE Qt6::Core Qt6::Gui OpenGL::GL)
copy_runtime_dlls_to_target(test_appstate)
add_test(NAME AppStateTests COMMAND test_appstate)

add_executable(test_project
    unit/test_project.cpp
    ../src/core/project.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/engine/pluginmanager.cpp
)
target_include_directories(test_project PRIVATE ../src)
target_link_libraries(test_project PRIVATE Qt6::Core Qt6::Gui OpenGL::GL)
copy_runtime_dlls_to_target(test_project)
add_test(NAME ProjectTests COMMAND test_project)

add_executable(test_detector
    unit/test_detector.cpp
    ../src/engine/detector.cpp
    ../src/engine/yolomodel.cpp
)
target_include_directories(test_detector PRIVATE ../src)
target_link_libraries(test_detector PRIVATE Qt6::Gui)
if(OpenCV_FOUND)
    target_include_directories(test_detector PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(test_detector PRIVATE ${OpenCV_LIBS})
    target_compile_definitions(test_detector PRIVATE Z_HAS_OPENCV_DNN=1)
endif()
copy_runtime_dlls_to_target(test_detector)
add_test(NAME DetectorTests COMMAND test_detector)

add_executable(test_maskgenerator
    unit/test_maskgenerator.cpp
    ../src/engine/maskgenerator.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
)
target_include_directories(test_maskgenerator PRIVATE ../src)
target_link_libraries(test_maskgenerator PRIVATE Qt6::Gui)
copy_runtime_dlls_to_target(test_maskgenerator)
add_test(NAME MaskGeneratorTests COMMAND test_maskgenerator)

add_executable(test_maskpath
    unit/test_maskpath.cpp
    ../src/core/maskpath.cpp
    ../src/core/keyframe.cpp
)
target_include_directories(test_maskpath PRIVATE ../src)
add_test(NAME MaskPathTests COMMAND test_maskpath)

add_executable(test_cpueffects
    unit/test_cpueffects.cpp
    ../src/engine/cpueffects.cpp
)
target_include_directories(test_cpueffects PRIVATE ../src)
target_link_libraries(test_cpueffects PRIVATE Qt6::Core)
copy_runtime_dlls_to_target(test_cpueffects)
add_test(NAME CpuEffectsTests COMMAND test_cpueffects)

add_executable(test_colour
    unit/test_colour.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/colourspace.cpp
    ../src/engine/cpueffects.cpp
)
target_include_directories(test_colour PRIVATE ../src)
target_link_libraries(test_colour PRIVATE Qt6::Core
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE)
copy_runtime_dlls_to_target(test_colour)
add_test(NAME ColourTests COMMAND test_colour)

# Drives the real OpenGL pipeline shared by preview and export.
add_executable(test_render_masks
    unit/test_render_masks.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/core/project.cpp
    ../src/engine/pluginmanager.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/colourspace.cpp
    ../src/engine/cpueffects.cpp
    ../src/engine/detector.cpp
    ../src/engine/yolomodel.cpp
    ../src/engine/videoengine.cpp
    ../src/engine/audioengine.cpp
    ../src/engine/audiosource.cpp
    ../src/engine/audiovoice.cpp
    ../src/engine/audiofx.cpp
    ../src/core/audiotimeline.cpp
    ../src/engine/glwidget.cpp
    ../src/engine/lut.cpp
    ../src/engine/maskgenerator.cpp
    ../src/engine/shaders.cpp
    ../src/media/mediaimporter.cpp
    ../src/engine/glwidget.h
)
target_include_directories(test_render_masks PRIVATE ../src)
set_target_properties(test_render_masks PROPERTIES AUTOMOC ON)
target_compile_definitions(test_render_masks PRIVATE Z_SOURCE_PLUGINS_DIR="${CMAKE_SOURCE_DIR}/plugins")
target_link_libraries(test_render_masks PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Gui Qt6::OpenGL Qt6::OpenGLWidgets OpenGL::GL
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE
    PkgConfig::PORTAUDIO)
if(OpenCV_FOUND)
    target_include_directories(test_render_masks PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(test_render_masks PRIVATE ${OpenCV_LIBS})
    target_compile_definitions(test_render_masks PRIVATE Z_HAS_OPENCV_DNN=1)
endif()
copy_runtime_dlls_to_target(test_render_masks)
add_test(NAME RenderMaskTests COMMAND test_render_masks)
set_tests_properties(RenderMaskTests PROPERTIES LABELS "gpu")
# A GUI test must load the Qt runtime and platform plugins it was built
# against, not the deployment copies in dist/.
if(WIN32 AND DEFINED QT6_INSTALL_PREFIX)
    set(Z_QT_BIN_DIR "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_BINS}")
    set(Z_QT_PLUGIN_DIR "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_PLUGINS}")
    set(Z_RENDER_TEST_PATH "${Z_QT_BIN_DIR};$ENV{PATH}")
    string(REPLACE ";" "\\;" Z_RENDER_TEST_PATH "${Z_RENDER_TEST_PATH}")
    set_tests_properties(RenderMaskTests PROPERTIES ENVIRONMENT
        "PATH=${Z_RENDER_TEST_PATH};QT_PLUGIN_PATH=${Z_QT_PLUGIN_DIR}")
endif()

# Performance benchmark; built with the tests but not run by ctest.
add_executable(bench_playback
    bench/bench_playback.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/colourspace.cpp
    ../src/engine/cpueffects.cpp
    ../src/engine/maskgenerator.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
)
target_include_directories(bench_playback PRIVATE ../src)
target_link_libraries(bench_playback PRIVATE Qt6::Core Qt6::Gui
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE)
if(WIN32)
    target_link_libraries(bench_playback PRIVATE psapi)
endif()

# Export / per-effect benchmark harness (not run by ctest).
add_executable(bench_export
    bench/bench_export.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/core/project.cpp
    ../src/engine/pluginmanager.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/colourspace.cpp
    ../src/engine/cpueffects.cpp
    ../src/engine/detector.cpp
    ../src/engine/yolomodel.cpp
    ../src/engine/videoengine.cpp
    ../src/engine/audioengine.cpp
    ../src/engine/audiosource.cpp
    ../src/engine/audiovoice.cpp
    ../src/engine/audiofx.cpp
    ../src/core/audiotimeline.cpp
    ../src/engine/glwidget.cpp
    ../src/engine/lut.cpp
    ../src/engine/maskgenerator.cpp
    ../src/engine/shaders.cpp
    ../src/media/mediaimporter.cpp
    ../src/media/exportencoder.cpp
    ../src/engine/glwidget.h
)
target_include_directories(bench_export PRIVATE ../src)
set_target_properties(bench_export PROPERTIES AUTOMOC ON)
target_link_libraries(bench_export PRIVATE
    Qt6::Core Qt6::Widgets Qt6::Gui Qt6::OpenGL Qt6::OpenGLWidgets OpenGL::GL
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE
    PkgConfig::PORTAUDIO)
if(OpenCV_FOUND)
    target_include_directories(bench_export PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(bench_export PRIVATE ${OpenCV_LIBS})
    target_compile_definitions(bench_export PRIVATE Z_HAS_OPENCV_DNN=1)
endif()

# ---------------------------------------------------------------------------
# Editor harness: the whole application (minus main.cpp) driven in-process.
set(Z_EDITOR_APP_SOURCES)
foreach(z_src IN LISTS Z_SOURCES Z_HEADERS)
    if(NOT z_src STREQUAL "src/main.cpp")
        list(APPEND Z_EDITOR_APP_SOURCES "${CMAKE_SOURCE_DIR}/${z_src}")
    endif()
endforeach()

function(z_add_editor_executable target_name)
    add_executable(${target_name} ${ARGN} editor/editor_harness.cpp editor/editor_harness.h ${Z_EDITOR_APP_SOURCES})
    target_include_directories(${target_name} PRIVATE ../src editor)
    target_compile_definitions(${target_name} PRIVATE Z_APP_VERSION="${PROJECT_VERSION}")
    # Function names and line tables for debugger backtraces of hangs.
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target_name} PRIVATE -g1)
    endif()
    set_target_properties(${target_name} PROPERTIES AUTOMOC ON)
    target_link_libraries(${target_name} PRIVATE
        Qt6::Core Qt6::Widgets Qt6::Gui Qt6::Network Qt6::OpenGL Qt6::OpenGLWidgets OpenGL::GL
        PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE
        PkgConfig::PORTAUDIO ${Z_SQLITE_TARGET})
    if(OpenCV_FOUND)
        target_include_directories(${target_name} PRIVATE ${OpenCV_INCLUDE_DIRS})
        target_link_libraries(${target_name} PRIVATE ${OpenCV_LIBS})
        target_compile_definitions(${target_name} PRIVATE Z_HAS_OPENCV_DNN=1)
    endif()
endfunction()

# Editing-experience benchmarks (not run by ctest).
z_add_editor_executable(editor_bench editor/editor_bench.cpp)
if(WIN32)
    target_link_libraries(editor_bench PRIVATE psapi)
endif()

# Functional tests on the real main window (recovery, autosave, saving,
# missing media, undo/redo, export dialog, failures). Needs a GPU session
# and the FFmpeg CLI; skips otherwise.
z_add_editor_executable(test_editor editor/test_editor.cpp)
if(WIN32)
    target_link_libraries(test_editor PRIVATE psapi)
endif()
copy_runtime_dlls_to_target(test_editor)
add_test(NAME EditorTests COMMAND test_editor)
set_tests_properties(EditorTests PROPERTIES LABELS "gpu" TIMEOUT 900)
if(WIN32 AND DEFINED QT6_INSTALL_PREFIX)
    set_tests_properties(EditorTests PROPERTIES ENVIRONMENT
        "PATH=${Z_RENDER_TEST_PATH};QT_PLUGIN_PATH=${Z_QT_PLUGIN_DIR}")
endif()
# Playback checks verify the signal through the capture tap; keep the speakers quiet.
set_property(TEST EditorTests APPEND PROPERTY ENVIRONMENT "Z_AUDIO_MUTED=1")

# Timeline editing model (linked selection, group moves, clipboard, links).
add_executable(test_timelineedit
    unit/test_timelineedit.cpp
    ../src/core/timelineedit.cpp
    ../src/core/edl.cpp
    ../src/core/project.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/engine/pluginmanager.cpp
)
target_include_directories(test_timelineedit PRIVATE ../src)
target_link_libraries(test_timelineedit PRIVATE Qt6::Core Qt6::Gui OpenGL::GL)
copy_runtime_dlls_to_target(test_timelineedit)
add_test(NAME TimelineEditTests COMMAND test_timelineedit)

# Clip time remapping, volume envelope and the edits that must preserve them.
add_executable(test_cliptime
    unit/test_cliptime.cpp
    ../src/core/timelineedit.cpp
    ../src/core/project.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/engine/pluginmanager.cpp
)
target_include_directories(test_cliptime PRIVATE ../src)
target_link_libraries(test_cliptime PRIVATE Qt6::Core Qt6::Gui OpenGL::GL)
copy_runtime_dlls_to_target(test_cliptime)
add_test(NAME ClipTimeTests COMMAND test_cliptime)

# Audio playback: timeline segment building, streaming decode, mixing,
# sample-rate conversion and the real-time ring/clock (device optional).
add_executable(test_audio
    unit/test_audio.cpp
    ../src/core/audiotimeline.cpp
    ../src/core/project.cpp
    ../src/core/timelineedit.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/engine/pluginmanager.cpp
    ../src/engine/audiosource.cpp
    ../src/engine/audiovoice.cpp
    ../src/engine/audiofx.cpp
    ../src/engine/audioengine.cpp
    ../src/engine/waveformcache.cpp
    ../src/engine/waveformcache.h
    ../src/engine/loudness.cpp
    ../src/core/autoduck.cpp
)
target_include_directories(test_audio PRIVATE ../src)
target_link_libraries(test_audio PRIVATE Qt6::Core Qt6::Gui OpenGL::GL
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWRESAMPLE PkgConfig::PORTAUDIO)
set_target_properties(test_audio PROPERTIES AUTOMOC ON)
copy_runtime_dlls_to_target(test_audio)
add_test(NAME AudioTests COMMAND test_audio)
# The device part still runs (callbacks, clock, levels) but writes silence.
set_tests_properties(AudioTests PROPERTIES ENVIRONMENT "Z_AUDIO_MUTED=1")

# Genuine datamosh transition renderer (needs the FFmpeg CLI; skips without it).
add_executable(test_transitions
    unit/test_transitions.cpp
    ../src/media/datamoshtransition.cpp
    ../src/media/mediaimporter.cpp
    ../src/media/exportencoder.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/colourspace.cpp
    ../src/engine/cpueffects.cpp
)
target_include_directories(test_transitions PRIVATE ../src)
target_link_libraries(test_transitions PRIVATE Qt6::Core Qt6::Gui
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE)
copy_runtime_dlls_to_target(test_transitions)
add_test(NAME TransitionTests COMMAND test_transitions)
set_tests_properties(TransitionTests PROPERTIES TIMEOUT 300)

# Effect library organisation: bundled plugin folders, generated default
# plugins, duplicate plugin ids and the effects browser tree.
add_executable(test_plugins
    unit/test_plugins.cpp
    ../src/core/keyframe.cpp
    ../src/engine/pluginmanager.cpp
    ../src/ui/components/effectsbrowser.cpp
    ../src/ui/components/effectsbrowser.h
)
target_include_directories(test_plugins PRIVATE ../src)
set_target_properties(test_plugins PROPERTIES AUTOMOC ON)
target_compile_definitions(test_plugins PRIVATE Z_SOURCE_PLUGINS_DIR="${CMAKE_SOURCE_DIR}/plugins")
target_link_libraries(test_plugins PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
copy_runtime_dlls_to_target(test_plugins)
add_test(NAME PluginTests COMMAND test_plugins)
if(WIN32 AND DEFINED QT6_INSTALL_PREFIX)
    set_tests_properties(PluginTests PROPERTIES ENVIRONMENT
        "PATH=${Z_RENDER_TEST_PATH};QT_PLUGIN_PATH=${Z_QT_PLUGIN_DIR}")
endif()

if(WIN32 AND EXISTS "${Z_WINDOWS_RUNTIME_DIR}")
    set(Z_TEST_PATH_ENV "${Z_WINDOWS_RUNTIME_DIR};$ENV{PATH}")
    string(REPLACE ";" "\\;" Z_TEST_PATH_ENV "${Z_TEST_PATH_ENV}")
    foreach(test_name IN ITEMS KeyframeTests MediaImporterTests AppStateTests ProjectTests DetectorTests MaskGeneratorTests MaskPathTests CpuEffectsTests ColourTests)
        set_tests_properties(${test_name} PROPERTIES ENVIRONMENT "PATH=${Z_TEST_PATH_ENV}")
    endforeach()
endif()
