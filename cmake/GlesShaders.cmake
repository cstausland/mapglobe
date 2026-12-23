# The shaders' text for OpenGL ES 3.0 and WebGL 2, made from shaders/ into a C++ file:
#
#   cmake -DSHADER_DIR=... -DOUTPUT=... -P GlesShaders.cmake
#
# The sources are Vulkan-style GLSL (qsb reads them for Qt). For GLSL ES 3.00 the includes
# are put in, the precisions given, the bindings and the varyings' locations left out (the
# device sets the bindings by name; varyings are matched by name), the vertex index named
# as there, and the comments and indents taken away.

set(out "// Made by cmake/GlesShaders.cmake from shaders/. Not to be edited.\n\n")
string(APPEND out "#include \"gles/gles_shaders.hpp\"\n\nnamespace mapglobe::gles {\n\n")
string(APPEND out "const char* shader_text(std::string_view name) {\n")
file(GLOB files "${SHADER_DIR}/*.vert" "${SHADER_DIR}/*.frag")
list(SORT files)
foreach(file IN LISTS files)
    get_filename_component(name "${file}" NAME)
    file(READ "${file}" text)
    file(GLOB includes "${SHADER_DIR}/*.glsl")
    foreach(include IN LISTS includes)
        get_filename_component(include_name "${include}" NAME)
        file(READ "${include}" include_text)
        string(REPLACE "#include \"${include_name}\"" "${include_text}" text "${text}")
    endforeach()
    string(REPLACE "\r" "" text "${text}")
    string(REGEX REPLACE "//[^\n]*" "" text "${text}")
    string(REPLACE "#extension GL_GOOGLE_include_directive : require" "" text "${text}")
    string(REPLACE "#version 440" "" text "${text}")
    # Not in GLSL ES 3.00, whose compilers keep the sums as they are written
    string(REPLACE "precise " "" text "${text}")
    string(REPLACE "gl_VertexIndex" "gl_VertexID" text "${text}")
    string(REPLACE "layout(std140, binding = " "layout(std140) BINDING(" text "${text}")
    string(REGEX REPLACE "BINDING\\([0-9]+\\)" "" text "${text}")
    string(REGEX REPLACE "layout\\(binding = [0-9]+\\)" "" text "${text}")
    # A vertex shader's inputs and a fragment shader's outputs keep their locations
    if(name MATCHES "\\.vert$")
        string(REGEX REPLACE "layout\\(location = [0-9]+\\)( centroid| flat|) out" "\\1 out" text "${text}")
    else()
        string(REGEX REPLACE "layout\\(location = [0-9]+\\)( centroid| flat|) in" "\\1 in" text "${text}")
    endif()
    string(REGEX REPLACE "[ \t]+\n" "\n" text "${text}")
    string(REGEX REPLACE "\n[ \t\n]+" "\n" text "${text}")
    string(REGEX REPLACE "^\n+" "" text "${text}")
    if(text MATCHES "#include|binding =")
        message(FATAL_ERROR "${name}: something is left that GLSL ES 3.00 does not have")
    endif()
    string(APPEND out "    if (name == \"${name}\") {\n        return R\"GLSL(#version 300 es\n"
        "precision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
        "precision highp sampler3D;\nprecision highp sampler2DShadow;\n${text})GLSL\";\n    }\n")
endforeach()
string(APPEND out "    return nullptr;\n}\n\n} // namespace mapglobe::gles\n")
file(WRITE "${OUTPUT}" "${out}")
