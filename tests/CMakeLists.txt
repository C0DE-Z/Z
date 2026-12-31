
enable_testing()

# keep assert checks active in release tests
foreach(z_flag_var CMAKE_CXX_FLAGS_RELEASE CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL)
    string(REPLACE "-DNDEBUG" "" ${z_flag_var} "${${z_flag_var}}")
    string(REPLACE "/DNDEBUG" "" ${z_flag_var} "${${z_flag_var}}")
endforeach()

find_package(Qt6 REQUIRED COMPONENTS Test)

# same as the app (see the top level CMakeLists), for the test's own reference too
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(../src/engine/cpueffects.cpp unit/test_cpueffects.cpp
        PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
endif()

# sanitizer builds run several times slower, a speed check there only measures that
if(Z_SANITIZE)
    add_compile_definitions(Z_TEST_SANITIZED=1)
endif()

add_executable(test_keyframe
    unit/test_keyframe.cpp
    ../src/core/keyframe.cpp
)
target_include_directories(test_keyframe PRIVATE ../src)
target_link_libraries(test_keyframe PRIVATE Qt6::Core)
add_test(NAME KeyframeTests COMMAND test_keyframe)

add_executable(test_mediaimporter
    unit/test_mediaimporter.cpp
    ../src/media/mediaimporter.cpp
)
target_include_directories(test_mediaimporter PRIVATE ../src)
target_link_libraries(test_mediaimporter PRIVATE Qt6::Core Qt6::Widgets PkgConfig::AVFORMAT)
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
add_test(NAME DetectorTests COMMAND test_detector)

add_executable(test_maskgenerator
    unit/test_maskgenerator.cpp
    ../src/engine/maskgenerator.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
)
target_include_directories(test_maskgenerator PRIVATE ../src)
target_link_libraries(test_maskgenerator PRIVATE Qt6::Gui)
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
add_test(NAME ColourTests COMMAND test_colour)

# drives the real OpenGL pipeline shared by preview and export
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
    ../src/engine/previewdecode.cpp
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
add_test(NAME RenderMaskTests COMMAND test_render_masks)
set_tests_properties(RenderMaskTests PROPERTIES LABELS "gpu")
# resolve runtimes from the selected toolchain. deployment DLLs can shadow
# a different version of qt, FFmpeg or the compiler runtime next to a test
if(WIN32 AND DEFINED QT6_INSTALL_PREFIX)
    set(Z_QT_BIN_DIR "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_BINS}")
    set(Z_QT_PLUGIN_DIR "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_PLUGINS}")
    set(Z_RENDER_TEST_PATH "${Z_QT_BIN_DIR};$ENV{PATH}")
    string(REPLACE ";" "\\;" Z_RENDER_TEST_PATH "${Z_RENDER_TEST_PATH}")
    set_tests_properties(RenderMaskTests PROPERTIES ENVIRONMENT
        "PATH=${Z_RENDER_TEST_PATH};QT_PLUGIN_PATH=${Z_QT_PLUGIN_DIR}")
endif()

# performance benchmark; built with the tests but not run by ctest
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

# export / per-effect benchmark harness (not run by ctest)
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
    ../src/engine/previewdecode.cpp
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

# editor harness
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
    # function names and line tables for debugger backtraces of hangs
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target_name} PRIVATE -g1)
    endif()
    set_target_properties(${target_name} PROPERTIES AUTOMOC ON)
    target_link_libraries(${target_name} PRIVATE
        z_spatial
        z_stack_preview
        z_sandbox_plugins
        Qt6::Core Qt6::Widgets Qt6::Gui Qt6::Network Qt6::OpenGL Qt6::OpenGLWidgets OpenGL::GL
        PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE
        PkgConfig::PORTAUDIO ${Z_SQLITE_TARGET} ZLIB::ZLIB)
    if(OpenCV_FOUND)
        target_include_directories(${target_name} PRIVATE ${OpenCV_INCLUDE_DIRS})
        target_link_libraries(${target_name} PRIVATE ${OpenCV_LIBS})
        target_compile_definitions(${target_name} PRIVATE Z_HAS_OPENCV_DNN=1)
    endif()
endfunction()

# editing-experience benchmarks (not run by ctest)
z_add_editor_executable(editor_bench editor/editor_bench.cpp)
if(WIN32)
    target_link_libraries(editor_bench PRIVATE psapi)
endif()

z_add_editor_executable(test_editor
    editor/test_editor.cpp
    editor/test_interaction.cpp
    editor/test_polish.cpp
    editor/test_shortcuts.cpp
    editor/test_spatial_fx.cpp
    editor/test_continuity.cpp)
target_link_libraries(test_editor PRIVATE Qt6::Test)
z_stage_plugins(z_test_plugins test_editor)
add_dependencies(editor_bench z_test_plugins)
add_dependencies(bench_export z_test_plugins)
if(WIN32)
    target_link_libraries(test_editor PRIVATE psapi)
endif()
add_test(NAME EditorTests COMMAND test_editor)
set_tests_properties(EditorTests PROPERTIES LABELS "gpu" TIMEOUT 900)
if(WIN32 AND DEFINED QT6_INSTALL_PREFIX)
    set_tests_properties(EditorTests PROPERTIES ENVIRONMENT
        "PATH=${Z_RENDER_TEST_PATH};QT_PLUGIN_PATH=${Z_QT_PLUGIN_DIR}")
endif()
# playback checks verify the signal through the capture tap; keep the speakers quiet
set_property(TEST EditorTests APPEND PROPERTY ENVIRONMENT "Z_AUDIO_MUTED=1")
if(EXISTS "${CMAKE_SOURCE_DIR}/media/Example.mp4")
    set_property(TEST EditorTests APPEND PROPERTY ENVIRONMENT "Z_EDITOR_DEMO=${CMAKE_SOURCE_DIR}/media/Example.mp4")
endif()

# stacked preview scheduling and storage do not require an OpenGL context
add_executable(test_stackpreview unit/test_stackpreview.cpp ../src/core/keyframe.cpp)
target_link_libraries(test_stackpreview PRIVATE z_stack_preview)
add_test(NAME StackPreviewTests COMMAND test_stackpreview)

# timeline editing model (linked selection, group moves, clipboard, links)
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
add_test(NAME TimelineEditTests COMMAND test_timelineedit)

# premiere pro projects read against real files saved by premiere
add_executable(test_premiere
    unit/test_premiere.cpp
    ../src/core/premiere.cpp
    ../src/core/project.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/engine/pluginmanager.cpp
)
target_include_directories(test_premiere PRIVATE ../src)
target_compile_definitions(test_premiere PRIVATE Z_PREMIERE_SAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/data/premiere")
target_link_libraries(test_premiere PRIVATE Qt6::Core Qt6::Gui OpenGL::GL ZLIB::ZLIB)
add_test(NAME PremiereTests COMMAND test_premiere)

# 3d scenes, geometry, model files and surface poses. no graphics card needed
add_executable(test_spatial unit/test_spatial.cpp)
target_link_libraries(test_spatial PRIVATE z_spatial)
add_test(NAME SpatialTests COMMAND test_spatial)
add_executable(test_tracking unit/test_tracking.cpp)
target_link_libraries(test_tracking PRIVATE z_spatial)
add_test(NAME TrackingTests COMMAND test_tracking)
add_executable(test_reconstruct unit/test_reconstruct.cpp)
target_link_libraries(test_reconstruct PRIVATE z_spatial)
add_test(NAME ReconstructTests COMMAND test_reconstruct)
add_executable(test_spatial_render unit/test_spatial_render.cpp)
target_link_libraries(test_spatial_render PRIVATE z_spatial)
add_test(NAME SpatialRenderTests COMMAND test_spatial_render)
set_tests_properties(SpatialRenderTests PROPERTIES LABELS "gpu")
if(WIN32 AND DEFINED QT6_INSTALL_PREFIX)
    set_tests_properties(SpatialRenderTests PROPERTIES ENVIRONMENT
        "PATH=${Z_RENDER_TEST_PATH};QT_PLUGIN_PATH=${Z_QT_PLUGIN_DIR}")
endif()

# clip time remapping, volume envelope and the edits that must preserve them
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
add_test(NAME ClipTimeTests COMMAND test_cliptime)

# audio playback: timeline segment building, streaming decode, mixing,
# sample-rate conversion and the real-time ring/clock (device optional)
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
add_test(NAME AudioTests COMMAND test_audio)
# the device part still runs (callbacks, clock, levels) but writes silence
set_tests_properties(AudioTests PROPERTIES ENVIRONMENT "Z_AUDIO_MUTED=1")

# depth maps: alignment, smoothing and the cache. the network itself only with Z_TEST_DEPTH_MODEL
add_executable(test_depth
    unit/test_depth.cpp
    ../src/engine/depthmodel.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/colourspace.cpp
    ../src/engine/cpueffects.cpp
)
target_link_libraries(test_depth PRIVATE z_spatial
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE)
add_test(NAME DepthTests COMMAND test_depth)

# from an encoded video to surface tracks, a solved camera and geometry
add_executable(test_spatialjobs
    unit/test_spatialjobs.cpp
    ../src/engine/spatialjobs.cpp
    ../src/engine/depthmodel.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/colourspace.cpp
    ../src/engine/cpueffects.cpp
)
target_link_libraries(test_spatialjobs PRIVATE z_spatial
    PkgConfig::AVFORMAT PkgConfig::AVCODEC PkgConfig::AVUTIL PkgConfig::SWSCALE PkgConfig::SWRESAMPLE)
add_test(NAME SpatialJobTests COMMAND test_spatialjobs)
set_tests_properties(SpatialJobTests PROPERTIES TIMEOUT 300)

# skip codec transition tests without the FFmpeg cli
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
add_test(NAME TransitionTests COMMAND test_transitions)
set_tests_properties(TransitionTests PROPERTIES TIMEOUT 300)

# encoder choice, fallback and FFmpeg arguments. no encoder runs
add_executable(test_exportencoder unit/test_exportencoder.cpp ../src/media/exportencoder.cpp)
target_include_directories(test_exportencoder PRIVATE ../src)
target_link_libraries(test_exportencoder PRIVATE Qt6::Core PkgConfig::AVUTIL)
add_test(NAME ExportEncoderTests COMMAND test_exportencoder)

# effect library organisation: bundled plugin folders, generated default
# plugins, duplicate plugin ids and the effects browser tree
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
target_link_libraries(test_plugins PRIVATE z_spatial Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME PluginTests COMMAND test_plugins)
if(WIN32 AND DEFINED QT6_INSTALL_PREFIX)
    set_tests_properties(PluginTests PROPERTIES ENVIRONMENT
        "PATH=${Z_RENDER_TEST_PATH};QT_PLUGIN_PATH=${Z_QT_PLUGIN_DIR}")
endif()

# everything that reads the plugin library may meet sandboxed plugins
foreach(z_target test_appstate test_project test_render_masks bench_export test_timelineedit
        test_cliptime test_audio test_plugins test_premiere)
    target_link_libraries(${z_target} PRIVATE z_sandbox_plugins)
endforeach()

# sandboxed plugins: the bundled example, hostile modules and the sdk itself.
# wasmtime is linked directly too, for wat2wasm
add_executable(test_sandboxplugins unit/test_sandboxplugins.cpp)
target_include_directories(test_sandboxplugins PRIVATE ../src)
target_link_libraries(test_sandboxplugins PRIVATE z_sandbox_plugins Qt6::Core)
target_compile_definitions(test_sandboxplugins PRIVATE Z_SOURCE_PLUGINS_DIR="${CMAKE_SOURCE_DIR}/plugins"
    Z_SANDBOX_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/unit/sandbox")
if(Z_WASMTIME_FOUND)
    target_compile_definitions(test_sandboxplugins PRIVATE Z_SANDBOX_PLUGINS=1)
    target_link_libraries(test_sandboxplugins PRIVATE z_wasmtime)
endif()
# rebuilds the sdk example when a clang with the wasm32 target is around
find_program(Z_WASM_CLANG NAMES clang++ clang)
if(Z_WASM_CLANG)
    target_compile_definitions(test_sandboxplugins PRIVATE Z_WASM_CLANG="${Z_WASM_CLANG}")
endif()
add_test(NAME SandboxPluginTests COMMAND test_sandboxplugins)
set_tests_properties(SandboxPluginTests PROPERTIES TIMEOUT 300)

get_property(z_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
list(FILTER z_test_targets INCLUDE REGEX "^test_")
add_custom_target(z_tests DEPENDS ${z_test_targets})
