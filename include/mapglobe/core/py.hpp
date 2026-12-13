// Python's numeric semantics, where the first version relied on them. The shared test
// cases hold Python's results, so these must give the same: `%` on floats takes the
// sign of the divisor (C's fmod takes the dividend's), and math.radians/degrees multiply
// by a constant rather than divide. Also Python's way of writing and reading numbers and
// strings (repr, float(), int()), which an application's texts and saved files may
// depend on. As Python's, they write and read numbers with a point whatever C locale the
// program has set (printf and strtod take its decimal point, a comma in many; Qt sets the
// user's locale on Linux and macOS).

#pragma once

#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace mapglobe::py {

/// Python's float `x % y` (CPython's float_rem).
inline double mod(double x, double y) {
    double r = std::fmod(x, y);
    if (r != 0.0) {
        if ((y < 0.0) != (r < 0.0)) {
            r += y;
        }
    } else {
        r = std::copysign(0.0, y);
    }
    return r;
}

/// math.radians: x * (pi / 180).
inline double radians(double degrees) {
    return degrees * (std::numbers::pi / 180.0);
}

/// math.degrees: x * (180 / pi).
inline double degrees(double radians) {
    return radians * (180.0 / std::numbers::pi);
}

/// f"{value:.{decimals}f}": correctly rounded (halves of the exact binary value to even),
/// as std::to_chars writes it. "nan", "inf", "-inf" as Python writes them.
std::string fixed(double value, int decimals);

/// f"{value:.{precision}g}" (f"{value:g}" is precision 6): `precision` significant digits,
/// in fixed notation when the exponent is from -4 to precision - 1, else with an exponent
/// of at least two digits; trailing zeros and a trailing point left out. "nan", "inf",
/// "-inf" as Python writes them (the C runtimes differ there).
std::string general(double value, int precision = 6);

/// round(value, ndigits): the double nearest to the correctly rounded decimal, as
/// CPython does it (through the decimal string). A negative ndigits rounds to a multiple
/// of 10^-ndigits, an exact half to even. std::overflow_error ("rounded value too large to
/// represent") when the result is beyond the largest double, as Python's OverflowError.
double round(double value, int ndigits);

/// numpy's sum of a contiguous float64 array: pairwise, eight running sums in blocks of
/// up to 128 (numpy's pairwise_sum). Not the same as a plain loop in the last bits.
double sum(std::span<const double> values);

/// repr(value) of a Python float: the shortest digits that read back as the same double
/// (as std::to_chars gives them), in fixed notation when 1e-4 <= |value| < 1e16, else
/// with an exponent of at least two digits ("1e-05", "1.5e+16"). A whole number in fixed
/// notation ends in ".0"; "inf", "-inf", "nan". str(value) is the same.
std::string repr(double value);

/// repr(text) of a Python str, text in UTF-8: in single quotes, or in double quotes when
/// it holds a single quote and no double quote. Backslashes, the quote, tabs, line ends
/// and other characters that are not printable are escaped as Python escapes them
/// (\t \n \r \xhh \uhhhh \Uhhhhhhhh). Not printable: control characters, separators
/// other than the space, format characters, surrogates and private-use characters
/// (Python asks the Unicode database; unassigned code points count as printable here). A
/// byte that is not part of valid UTF-8 is written as \xhh.
std::string repr(std::string_view text);

/// float(text): whitespace around it, an optional sign, digits with single underscores
/// between them, a point, an exponent; or inf, infinity, nan in any case. As in Python,
/// the digits may be any script's decimal digits (Arabic-Indic, full-width ...) and the
/// whitespace Unicode's, apart from U+001C-U+001F. Nothing when Python would raise
/// ValueError.
std::optional<double> parse_float(std::string_view text);

/// int(text) in base 10: whitespace around it, an optional sign, digits with single
/// underscores between them; digits and whitespace as parse_float() takes them. Nothing
/// when Python would raise ValueError, or when the number does not fit in 64 bits.
std::optional<std::int64_t> parse_int(std::string_view text);

} // namespace mapglobe::py
