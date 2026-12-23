# The RenderDevice on OpenGL ES 3.0 (mapglobe::gles), which is WebGL 2 in a browser: the
# core and the GL library, no Qt. The program gives the context.

file(GLOB MAPGLOBE_GLES_SHADER_FILES CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/*.vert"
    "${PROJECT_SOURCE_DIR}/shaders/*.frag" "${PROJECT_SOURCE_DIR}/shaders/*.glsl")
set(MAPGLOBE_GLES_SHADERS "${CMAKE_CURRENT_BINARY_DIR}/gles_shaders.cpp")
add_custom_command(OUTPUT "${MAPGLOBE_GLES_SHADERS}"
    COMMAND "${CMAKE_COMMAND}" "-DSHADER_DIR=${PROJECT_SOURCE_DIR}/shaders"
            "-DOUTPUT=${MAPGLOBE_GLES_SHADERS}" -P "${PROJECT_SOURCE_DIR}/cmake/GlesShaders.cmake"
    DEPENDS ${MAPGLOBE_GLES_SHADER_FILES} "${PROJECT_SOURCE_DIR}/cmake/GlesShaders.cmake"
    COMMENT "Making the shaders' text for OpenGL ES"
    VERBATIM)

add_library(mapglobe_gles STATIC
    "${PROJECT_SOURCE_DIR}/src/gles/globe_gles.cpp"
    "${PROJECT_SOURCE_DIR}/src/gles/gles_shaders.hpp"
    "${PROJECT_SOURCE_DIR}/include/mapglobe/gles/globe_gles.hpp"
    "${MAPGLOBE_GLES_SHADERS}")
add_library(mapglobe::gles ALIAS mapglobe_gles)
set_target_properties(mapglobe_gles PROPERTIES EXPORT_NAME gles POSITION_INDEPENDENT_CODE ON)
target_include_directories(mapglobe_gles PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(mapglobe_gles PUBLIC mapglobe_core)
mapglobe_target_options(mapglobe_gles)
if(EMSCRIPTEN)
    target_link_options(mapglobe_gles INTERFACE -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2)
endif()
