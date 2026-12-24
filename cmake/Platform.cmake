if(WIN32)
    # use the compiler's msys2 environment to avoid mixing headers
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

# gcc on the ubuntu 26.04 github runners targets x86-64-v3 (avx2, fma) unless told
# otherwise, and a binary from there dies on older cpus. distributed builds stay on
# the plain x86-64 baseline like the windows ones
option(Z_NATIVE_CPU "Optimize for the build machine's CPU (binaries are not portable)" OFF)
if(NOT Z_NATIVE_CPU AND NOT APPLE AND NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"
        AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    add_compile_options(-march=x86-64 -mtune=generic)
endif()
