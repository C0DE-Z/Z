# Distributed builds must not assume the CI runner's CPU features.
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
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Debug>:-g3 -O0>
    )
    if(Z_NATIVE_CPU)
        target_compile_options(${PROJECT_NAME} PRIVATE $<$<CONFIG:Release>:-march=native>)
    endif()
endif()
