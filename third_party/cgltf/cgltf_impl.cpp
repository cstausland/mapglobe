// The one translation unit with cgltf's implementation (cgltf.h is a single header). Only
// cgltf_parse and the accessor functions are used: the files a model needs come through the
// Host (globe_models), so cgltf's own file reading is never called.
//
// cgltf reads the JSON's numbers with atof, which takes the C locale's decimal point: where
// a program has set a locale with a decimal comma (Qt sets the user's on Linux and macOS),
// "0.5" would be read as 0. So they are read with std::from_chars here, or on Apple, whose
// libc++ has it for floating point only from macOS 26, with strtod_l in the C locale.

#include <charconv>
#include <cstring>

#if defined(__APPLE__)
#include <locale.h>
#include <stdlib.h>
#include <xlocale.h> // strtod_l, newlocale
#endif

namespace {

double read_number(const char* text) {
    double value = 0.0; // as atof, 0 when it is not a number
#if defined(__APPLE__)
    static const locale_t c_locale = newlocale(LC_ALL_MASK, "C", nullptr);
    value = strtod_l(text, nullptr, c_locale);
#else
    std::from_chars(text, text + std::strlen(text), value);
#endif
    return value;
}

} // namespace

#define CGLTF_ATOF(text) read_number(text)
#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
