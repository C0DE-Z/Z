cmake_minimum_required(VERSION 3.20)


if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_MAKE_PROGRAM AND NOT EXISTS "${CMAKE_MAKE_PROGRAM}")
    find_program(Z_NINJA_EXECUTABLE NAMES ninja ninja-build)
    if(Z_NINJA_EXECUTABLE)
        set(CMAKE_MAKE_PROGRAM "${Z_NINJA_EXECUTABLE}" CACHE FILEPATH "Ninja executable" FORCE)
    else()
        message(FATAL_ERROR "Ninja was not found. Install Ninja or reconfigure with another CMake generator.")
    endif()
endif()

project(z VERSION 1.1.33 LANGUAGES CXX)

# single config generators build with no optimization at all unless a type is given
get_property(Z_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT Z_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, Release, RelWithDebInfo or MinSizeRel" FORCE)
    message(STATUS "No build type given, using Release")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# bug hunting builds with gcc or clang, e.g. -DZ_SANITIZE=address,undefined
set(Z_SANITIZE "" CACHE STRING "Sanitizers to build everything with, for example address,undefined")
if(Z_SANITIZE AND NOT MSVC)
    add_compile_options(-fsanitize=${Z_SANITIZE} -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${Z_SANITIZE})
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(Platform)

# the cpu effects promise the plain double result byte for byte, and a fused
# multiply-add (any -march with fma) rounds differently
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(src/engine/cpueffects.cpp PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
endif()

include(Dependencies)

# keep region detection available without OpenCV dnn
find_package(OpenCV QUIET COMPONENTS core dnn imgproc)
# OpenCV 5 moved contour geometry and feature tracking into separate modules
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
    src/core/premiere.cpp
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
    src/engine/depthmodel.cpp
    src/engine/spatialjobs.cpp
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
    src/ui/mainwindow_spatial.cpp
    src/ui/spatial/spatialeditor.cpp
    src/ui/spatial/spatialviewport.cpp
    src/ui/spatial/spatialview.cpp
    src/ui/spatial/spatialpanel.cpp
    src/ui/spatial/footagepage.cpp
    src/ui/spatial/spatialtask.cpp
    src/ui/spatial/depthmodels.cpp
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
    src/core/apppaths.h
    src/core/utf8path.h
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
    src/core/premiere.h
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
    src/engine/depthmodel.h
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
    src/engine/framepool.h
    src/engine/shutdown.h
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
    src/ui/spatial/spatialeditor.h
    src/ui/spatial/spatialviewport.h
    src/ui/spatial/spatialview.h
    src/ui/spatial/spatialpanel.h
    src/ui/spatial/footagepage.h
    src/ui/spatial/spatialtask.h
    src/ui/spatial/depthmodels.h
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
    set_target_properties(z PROPERTIES
        MACOSX_BUNDLE_BUNDLE_NAME "Z"
        MACOSX_BUNDLE_GUI_IDENTIFIER "dev.codezey.z"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    )
else()
    add_executable(z ${Z_SOURCES} ${Z_HEADERS})
endif()

target_include_directories(z PRIVATE src)
target_compile_definitions(z PRIVATE Z_APP_VERSION="${PROJECT_VERSION}")

# windowed release builds still log to disk
option(Z_DEVELOPER_BUILD "Developer build: show a console window with logs" ON)
if(Z_DEVELOPER_BUILD)
    target_compile_definitions(z PRIVATE Z_DEVELOPER_BUILD=1)
elseif(WIN32)
    set_target_properties(z PROPERTIES WIN32_EXECUTABLE ON)
endif()

# keep labels out of the numeric version used for update checks
set(Z_BUILD_LABEL "" CACHE STRING "Build label shown next to the version; empty for releases")
if(Z_BUILD_LABEL)
    target_compile_definitions(z PRIVATE Z_BUILD_LABEL="${Z_BUILD_LABEL}")
endif()

include(CompilerOptions)

# private lossless frame store. use qt compression on systems without zstd
add_library(z_spatial STATIC
    src/spatial/scene.cpp
    src/spatial/planepose.cpp
    src/spatial/mesh.cpp
    src/spatial/meshfile.cpp
    src/spatial/particles.cpp
    src/spatial/depthstore.cpp
    src/spatial/subjects.cpp
    src/spatial/tracking.cpp
    src/spatial/solver.cpp
    src/spatial/reconstruct.cpp
    src/spatial/presets.cpp
    src/spatial/lightmatch.cpp
    src/spatial/renderer.cpp
    # shared with the editor, the linker only takes it when nobody else has it
    src/core/keyframe.cpp
)
target_include_directories(z_spatial PUBLIC src)
target_link_libraries(z_spatial PUBLIC Qt6::Core Qt6::Gui Qt6::OpenGL)

add_library(z_stack_preview STATIC src/engine/stackpreview.cpp src/engine/stackpreview.h)
target_include_directories(z_stack_preview PUBLIC src)
target_link_libraries(z_stack_preview PUBLIC Qt6::Core Qt6::Gui)
pkg_check_modules(STACK_ZSTD QUIET IMPORTED_TARGET libzstd)
if(TARGET PkgConfig::STACK_ZSTD)
    target_compile_definitions(z_stack_preview PRIVATE Z_STACK_ZSTD=1)
    target_link_libraries(z_stack_preview PRIVATE PkgConfig::STACK_ZSTD)
endif()

# c++ plugins compiled to webassembly run inside wasmtime when it's installed.
# without it the editor still builds and just skips .wasm plugins
option(Z_SANDBOX_PLUGINS "Run sandboxed C++ (WebAssembly) plugins with wasmtime when it is found" ON)
option(Z_REQUIRE_SANDBOX_PLUGINS "Stop when wasmtime is missing instead of building without it (releases)" OFF)
add_library(z_sandbox_plugins STATIC src/engine/sandboxplugins.cpp src/engine/sandboxplugins.h)
target_include_directories(z_sandbox_plugins PUBLIC src)
target_link_libraries(z_sandbox_plugins PUBLIC Qt6::Core)
set(Z_WASMTIME_FOUND OFF)
if(Z_SANDBOX_PLUGINS)
    find_path(WASMTIME_INCLUDE_DIR wasmtime.h)
    find_library(WASMTIME_LIBRARY NAMES wasmtime)
    if(WASMTIME_INCLUDE_DIR AND WASMTIME_LIBRARY)
        set(Z_WASMTIME_FOUND ON)
        add_library(z_wasmtime INTERFACE)
        target_include_directories(z_wasmtime INTERFACE ${WASMTIME_INCLUDE_DIR})
        target_link_libraries(z_wasmtime INTERFACE ${WASMTIME_LIBRARY})
        # the static library from the official c api archives brings no
        # system libraries along
        if(WASMTIME_LIBRARY MATCHES "\\.(a|lib)$" AND NOT WASMTIME_LIBRARY MATCHES "\\.dll\\.(a|lib)$")
            find_package(Threads REQUIRED)
            target_link_libraries(z_wasmtime INTERFACE Threads::Threads ${CMAKE_DL_LIBS})
            if(WIN32)
                target_compile_definitions(z_wasmtime INTERFACE WASM_API_EXTERN= WASI_API_EXTERN=)
                target_link_libraries(z_wasmtime INTERFACE ws2_32 advapi32 userenv ntdll shell32 ole32 bcrypt)
            elseif(APPLE)
                target_link_libraries(z_wasmtime INTERFACE "-framework CoreFoundation")
            else()
                target_link_libraries(z_wasmtime INTERFACE m)
            endif()
        endif()
        target_compile_definitions(z_sandbox_plugins PRIVATE Z_SANDBOX_PLUGINS=1)
        target_link_libraries(z_sandbox_plugins PRIVATE z_wasmtime)
        message(STATUS "Sandboxed plugins: on (${WASMTIME_LIBRARY})")
    elseif(Z_REQUIRE_SANDBOX_PLUGINS)
        message(FATAL_ERROR "wasmtime was not found. Install the wasmtime C API (MSYS2: libwasmtime, "
                            "elsewhere: installer/fetch-wasmtime.sh) or turn off Z_REQUIRE_SANDBOX_PLUGINS")
    else()
        message(STATUS "Sandboxed plugins: off, wasmtime was not found")
    endif()
endif()

target_link_libraries(z PRIVATE
    z_spatial
    z_stack_preview
    z_sandbox_plugins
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
    ZLIB::ZLIB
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

# a source build needs the same effect library as the installed editor,
# including when a shader changes without relinking the C++ executable
function(z_stage_plugins bundle target)
    if(CMAKE_VERSION VERSION_LESS 3.26)
        set(copy_command copy_directory)
    else()
        set(copy_command copy_directory_if_different)
    endif()
    # only code may sit next to the executable in a mac bundle or signing fails
    get_target_property(is_bundle ${target} MACOSX_BUNDLE)
    if(APPLE AND is_bundle)
        set(destination "$<TARGET_BUNDLE_CONTENT_DIR:${target}>/Resources/plugins")
    else()
        set(destination "$<TARGET_FILE_DIR:${target}>/plugins")
    endif()
    add_custom_target(${bundle}
        COMMAND ${CMAKE_COMMAND} -E ${copy_command}
            "${CMAKE_SOURCE_DIR}/plugins" "${destination}"
        COMMENT "Staging Z shader library for ${target}"
        VERBATIM)
    add_dependencies(${target} ${bundle})
endfunction()
z_stage_plugins(z_app_plugins z)

# cmake --install lays the app out the way each platform expects.
# src/core/apppaths.h looks for the shaders in these same places
include(GNUInstallDirs)
if(APPLE)
    # the staged shaders already sit in the bundle's resources
    install(TARGETS z BUNDLE DESTINATION .)
    install(FILES LICENSE DESTINATION z.app/Contents/Resources)
elseif(WIN32)
    install(TARGETS z RUNTIME DESTINATION .)
    install(DIRECTORY plugins/ DESTINATION plugins)
    install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)
else()
    install(TARGETS z RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(DIRECTORY plugins/ DESTINATION ${CMAKE_INSTALL_DATADIR}/z/plugins)
    install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/z)
    install(FILES installer/z.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
endif()

# wasmtime is linked into the app on linux and macos (see installer/fetch-wasmtime.sh),
# so its license goes along. on windows the package script collects it from msys2
if(Z_WASMTIME_FOUND AND NOT WIN32)
    get_filename_component(z_wasmtime_root "${WASMTIME_INCLUDE_DIR}" DIRECTORY)
    if(EXISTS "${z_wasmtime_root}/LICENSE")
        if(APPLE)
            install(FILES "${z_wasmtime_root}/LICENSE" DESTINATION z.app/Contents/Resources/licenses RENAME wasmtime-LICENSE)
        else()
            install(FILES "${z_wasmtime_root}/LICENSE" DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/z RENAME wasmtime-LICENSE)
        endif()
    endif()
endif()

# packaging builds disable test and benchmark targets
option(Z_BUILD_TESTS "Build the unit tests, editor tests and benchmarks" ON)
if(Z_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()

# depth models run through onnx runtime. windows gets it with DirectML below. elsewhere
# the one from installer/fetch-onnxruntime.sh goes into the package, or an installed one is used
set(Z_ONNXRUNTIME_ROOT "" CACHE PATH "Unpacked ONNX Runtime to build with and to ship (Linux, macOS)")
if(NOT WIN32)
    if(Z_ONNXRUNTIME_ROOT)
        set(ONNXRUNTIME_INCLUDE_DIR "${Z_ONNXRUNTIME_ROOT}/include")
        find_library(ONNXRUNTIME_LIBRARY onnxruntime PATHS "${Z_ONNXRUNTIME_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        file(GLOB z_ort_files "${Z_ONNXRUNTIME_ROOT}/lib/libonnxruntime.so*" "${Z_ONNXRUNTIME_ROOT}/lib/libonnxruntime.*.dylib")
        if(APPLE)
            set(z_ort_place z.app/Contents/Frameworks)
            set(z_ort_licenses z.app/Contents/Resources/licenses)
            set_target_properties(z PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks")
        else()
            set(z_ort_place ${CMAKE_INSTALL_LIBDIR}/z)
            set(z_ort_licenses ${CMAKE_INSTALL_DATADIR}/licenses/z)
            file(RELATIVE_PATH z_ort_from_bin "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}/z")
            set_target_properties(z PROPERTIES INSTALL_RPATH "$ORIGIN/${z_ort_from_bin}")
        endif()
        install(FILES ${z_ort_files} DESTINATION ${z_ort_place} PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
        install(FILES "${Z_ONNXRUNTIME_ROOT}/LICENSE" DESTINATION ${z_ort_licenses} RENAME onnxruntime-LICENSE)
        install(FILES "${Z_ONNXRUNTIME_ROOT}/ThirdPartyNotices.txt" DESTINATION ${z_ort_licenses} RENAME onnxruntime-ThirdPartyNotices.txt)
    endif()
    find_path(ONNXRUNTIME_INCLUDE_DIR onnxruntime_cxx_api.h PATH_SUFFIXES onnxruntime onnxruntime/core/session)
    find_library(ONNXRUNTIME_LIBRARY onnxruntime)
    if(ONNXRUNTIME_INCLUDE_DIR AND ONNXRUNTIME_LIBRARY)
        message(STATUS "ONNX Runtime: ${ONNXRUNTIME_LIBRARY}")
        foreach(target z test_editor editor_bench test_depth test_spatialjobs)
            if(TARGET ${target})
                target_link_libraries(${target} PRIVATE "${ONNXRUNTIME_LIBRARY}")
                set_source_files_properties("${CMAKE_SOURCE_DIR}/src/engine/depthmodel.cpp" TARGET_DIRECTORY ${target}
                    PROPERTIES COMPILE_DEFINITIONS Z_ONNXRUNTIME=1 INCLUDE_DIRECTORIES "${ONNXRUNTIME_INCLUDE_DIR}")
            endif()
        endforeach()
    endif()
endif()

if(WIN32 AND OpenCV_FOUND AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "[Aa][Rr][Mm]")
    option(Z_DIRECTML "Enable ONNX Runtime DirectML for Windows x64 YOLO" ON)
    if(Z_DIRECTML)
        include(DirectML)
    endif()
endif()
