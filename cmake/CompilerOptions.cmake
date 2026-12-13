# CompilerOptions.cmake - Standardized compiler flags and warnings

# Release binaries are distributed, so they must not depend on the build
# machine's CPU. -march=native on a CI runner with AVX-512 produced binaries
# that crashed at startup (illegal instruction) on CPUs without it. Enable this
# only for builds that run on the machine that compiled them.
option(Z_NATIVE_CPU "Optimize for the build machine's CPU (binaries are not portable)" OFF)

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE
        /W4
        /WX-
        /permissive-
        /Zc:__cplusplus
        /utf-8
        $<$<CONFIG:Release>:/O2 /Oi /Ot /GL>
    )
    target_link_options(${PROJECT_NAME} PRIVATE
        $<$<CONFIG:Release>:/LTCG>
    )
else()
    target_compile_options(${PROJECT_NAME} PRIVATE
        -Wall
        -Wextra
        -Wno-unused-parameter
        -Wno-unused-function
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Debug>:-g3 -O0>
    )
    if(Z_NATIVE_CPU)
        target_compile_options(${PROJECT_NAME} PRIVATE $<$<CONFIG:Release>:-march=native>)
    endif()
endif()
