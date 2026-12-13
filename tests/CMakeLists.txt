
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

# Drives the real OpenGL pipeline shared by preview and export.
add_executable(test_render_masks
    unit/test_render_masks.cpp
    ../src/core/keyframe.cpp
    ../src/core/maskpath.cpp
    ../src/core/project.cpp
    ../src/engine/pluginmanager.cpp
    ../src/engine/videodecoder.cpp
    ../src/engine/cpueffects.cpp
    ../src/engine/detector.cpp
    ../src/engine/videoengine.cpp
    ../src/engine/audioengine.cpp
    ../src/engine/glwidget.cpp
    ../src/engine/maskgenerator.cpp
    ../src/engine/shaders.cpp
    ../src/media/mediaimporter.cpp
    ../src/engine/glwidget.h
)
target_include_directories(test_render_masks PRIVATE ../src)
set_target_properties(test_render_masks PROPERTIES AUTOMOC ON)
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

if(WIN32 AND EXISTS "${Z_WINDOWS_RUNTIME_DIR}")
    set(Z_TEST_PATH_ENV "${Z_WINDOWS_RUNTIME_DIR};$ENV{PATH}")
    string(REPLACE ";" "\\;" Z_TEST_PATH_ENV "${Z_TEST_PATH_ENV}")
    foreach(test_name IN ITEMS KeyframeTests MediaImporterTests AppStateTests ProjectTests DetectorTests MaskGeneratorTests MaskPathTests)
        set_tests_properties(${test_name} PROPERTIES ENVIRONMENT "PATH=${Z_TEST_PATH_ENV}")
    endforeach()
endif()
