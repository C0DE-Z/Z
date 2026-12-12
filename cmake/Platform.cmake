# Platform.cmake - Cross-platform environment and prefix configuration

if(WIN32)
    # MSYS2: use the environment that owns the compiler (ucrt64, mingw64,
    # clang64...). Never add a fixed path: CI runners ship a preinstalled
    # C:/msys64 whose headers must not leak into a different environment.
    get_filename_component(Z_COMPILER_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(Z_MSYS_PREFIX "${Z_COMPILER_BIN_DIR}" DIRECTORY)
    if(EXISTS "${Z_MSYS_PREFIX}/include" AND EXISTS "${Z_MSYS_PREFIX}/lib/cmake/Qt6")
        list(APPEND CMAKE_PREFIX_PATH "${Z_MSYS_PREFIX}")
        include_directories("${Z_MSYS_PREFIX}/include")
    endif()
    add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
elseif(APPLE)
    if(EXISTS "/opt/homebrew")
        list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew")
        include_directories("/opt/homebrew/include")
        link_directories("/opt/homebrew/lib")
    elseif(EXISTS "/usr/local")
        list(APPEND CMAKE_PREFIX_PATH "/usr/local")
        include_directories("/usr/local/include")
        link_directories("/usr/local/lib")
    endif()
endif()
