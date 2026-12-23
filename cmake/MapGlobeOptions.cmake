# Compiler options for MapGlobe's own targets.

function(mapglobe_target_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /bigobj)
        # The core uses M_PI and friends nowhere; std::numbers instead.
        # A process may have loaded an older C++ runtime before (a Python program's other
        # packages bring theirs), in which std::mutex must be made at run time.
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX
            _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
        if(MAPGLOBE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual
            -Wcast-align -Wformat=2 -Wimplicit-fallthrough)
        if(MAPGLOBE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# Options for programs (the tests).
function(mapglobe_program_options target)
    mapglobe_target_options(${target})
    if(EMSCRIPTEN)
        # Programs run under Node.js with direct access to the real file system.
        target_link_options(${target} PRIVATE -sALLOW_MEMORY_GROWTH=1 -sNODERAWFS=1 -sEXIT_RUNTIME=1)
    endif()
endfunction()
