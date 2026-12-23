// The shaders as GLSL ES 3.00 text (cmake/GlesShaders.cmake makes the .cpp from shaders/).

#pragma once

#include <string_view>

namespace mapglobe::gles {

/// A shader's text by its file's name in shaders/ ("surface.vert"), or nullptr.
const char* shader_text(std::string_view name);

} // namespace mapglobe::gles
