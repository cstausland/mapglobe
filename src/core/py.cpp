#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#if defined(__APPLE__)
#include <locale.h>
#include <stdlib.h>
#include <xlocale.h> // strtod_l, newlocale
#endif

namespace mapglobe::py {

namespace {

/// std::from_chars for a double. Apple's libc++ has it only from macOS 26, so there
/// strtod_l in the C locale stands in (correctly rounded too, and blind to the process's
/// locale, as from_chars is). As from_chars: out of range only when the number rounds to
/// 0 or to infinity, and value unchanged then. The text must end with a '\0' at last.
std::from_chars_result double_from_chars(const char* first, const char* last, double& value) {
#if defined(__APPLE__)
    static const locale_t c_locale = newlocale(LC_ALL_MASK, "C", nullptr);
    char* end = nullptr;
    errno = 0;
    const double parsed = strtod_l(first, &end, c_locale);
    if (end == first || end > last) {
        return {first, std::errc::invalid_argument};
    }
    if (errno == ERANGE && (parsed == 0.0 || std::isinf(parsed))) {
        return {end, std::errc::result_out_of_range};
    }
    value = parsed;
    return {end, std::errc()};
#else
    return std::from_chars(first, last, value);
#endif
}

/// printf's "%.*f" or "%.*g" as in the C locale, whatever locale the program has set (where
/// it has a decimal comma, printf writes one).
std::string printed(double value, std::chars_format format, int precision) {
    std::string text(64, '\0');
    for (;;) {
        const auto [end, error] =
            std::to_chars(text.data(), text.data() + text.size(), value, format, precision);
        if (error == std::errc()) {
            text.resize(static_cast<std::size_t>(end - text.data()));
            return text;
        }
        text.resize(text.size() * 2); // a long number, or many decimals
    }
}

/// "nan", "inf" or "-inf", as Python writes them (the C runtimes differ there).
std::string not_finite(double value) {
    if (std::isnan(value)) {
        return "nan";
    }
    return value > 0 ? "inf" : "-inf";
}

/// A number that fixed() wrote, or in its form, read back: the double nearest to it.
/// std::overflow_error beyond the largest double, as Python's OverflowError.
double read_rounded(const std::string& text) {
    double value = 0.0;
    if (double_from_chars(text.data(), text.data() + text.size(), value).ec != std::errc()) {
        throw std::overflow_error("rounded value too large to represent");
    }
    return value;
}

} // namespace

std::string fixed(double value, int decimals) {
    if (!std::isfinite(value)) {
        return not_finite(value);
    }
    return printed(value, std::chars_format::fixed, decimals);
}

std::string general(double value, int precision) {
    if (!std::isfinite(value)) {
        return not_finite(value);
    }
    return printed(value, std::chars_format::general, precision);
}

double round(double value, int ndigits) {
    // CPython's bounds: beyond them a double has no such digit (NDIGITS_MAX, NDIGITS_MIN)
    if (!std::isfinite(value) || value == 0.0 || ndigits > 323) {
        return value;
    }
    if (ndigits < -308) {
        return 0.0 * value;
    }
    if (ndigits >= 0) {
        return read_rounded(fixed(value, ndigits));
    }
    // To a multiple of 10^k: the whole part's exact digits decide, a fraction makes a half
    // more than a half, and an exact half goes to even
    const double whole = std::trunc(value);
    const std::string digits = fixed(std::fabs(whole), 0);
    const auto k = static_cast<std::size_t>(-ndigits);
    if (digits.size() < k) {
        return std::copysign(0.0, value);
    }
    std::string result = digits.substr(0, digits.size() - k);
    const std::string_view dropped = std::string_view(digits).substr(digits.size() - k);
    int order = 0; // dropped compared with 500...0
    if (dropped[0] != '5') {
        order = dropped[0] < '5' ? -1 : 1;
    } else if (dropped.find_first_not_of('0', 1) != std::string_view::npos || value != whole) {
        order = 1;
    }
    if (result.empty()) {
        result = "0";
    }
    if (order > 0 || (order == 0 && (result.back() - '0') % 2 == 1)) {
        std::size_t i = result.size();
        while (i > 0 && result[i - 1] == '9') {
            result[--i] = '0';
        }
        if (i == 0) {
            result.insert(result.begin(), '1');
        } else {
            ++result[i - 1];
        }
    }
    if (result.find_first_not_of('0') == std::string::npos) {
        return std::copysign(0.0, value);
    }
    result.append(k, '0');
    const double rounded = read_rounded(result);
    return value < 0.0 ? -rounded : rounded;
}

namespace {

double pairwise_sum(const double* a, std::size_t n) {
    if (n < 8) {
        double res = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            res += a[i];
        }
        return res;
    }
    if (n <= 128) {
        double r[8];
        for (int k = 0; k < 8; ++k) {
            r[k] = a[k];
        }
        std::size_t i = 8;
        for (; i < n - (n % 8); i += 8) {
            for (int k = 0; k < 8; ++k) {
                r[k] += a[i + k];
            }
        }
        double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
        for (; i < n; ++i) {
            res += a[i];
        }
        return res;
    }
    std::size_t n2 = n / 2;
    n2 -= n2 % 8;
    return pairwise_sum(a, n2) + pairwise_sum(a + n2, n - n2);
}

} // namespace

double sum(std::span<const double> values) {
    return pairwise_sum(values.data(), values.size());
}

} // namespace mapglobe::py

namespace mapglobe::py {

std::string repr(double value) {
    if (std::isnan(value)) {
        return "nan";
    }
    if (std::isinf(value)) {
        return value > 0 ? "inf" : "-inf";
    }
    // The shortest digits that read back as the same double, as "d.ddde+XX".
    char buffer[64];
    const auto result =
        std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific);
    const std::string_view text(buffer, static_cast<std::size_t>(result.ptr - buffer));
    const bool negative = text.front() == '-';
    const std::size_t e = text.find('e');
    std::string digits;
    for (char c : text.substr(negative ? 1 : 0, e - (negative ? 1 : 0))) {
        if (c != '.') {
            digits += c;
        }
    }
    int exponent = 0;
    std::from_chars(text.data() + e + (text[e + 1] == '+' ? 2 : 1), text.data() + text.size(),
                    exponent);
    const int point = exponent + 1; // digits before the decimal point (CPython's decpt)
    const int count = static_cast<int>(digits.size());
    std::string out = negative ? "-" : "";
    if (point > -4 && point <= 16) {
        if (point <= 0) {
            out += "0." + std::string(static_cast<std::size_t>(-point), '0') + digits;
        } else if (point >= count) {
            out += digits + std::string(static_cast<std::size_t>(point - count), '0') + ".0";
        } else {
            out += digits.substr(0, static_cast<std::size_t>(point)) + "." +
                   digits.substr(static_cast<std::size_t>(point));
        }
    } else {
        out += digits.substr(0, 1);
        if (count > 1) {
            out += "." + digits.substr(1);
        }
        const int shown = point - 1;
        out += shown < 0 ? "e-" : "e+";
        const int magnitude = shown < 0 ? -shown : shown;
        if (magnitude < 10) {
            out += '0';
        }
        out += std::to_string(magnitude);
    }
    return out;
}

namespace {

/// Python's str.isprintable() for one code point above U+007E (see repr).
bool printable(char32_t c) {
    struct Range {
        char32_t first;
        char32_t last;
    };
    // Cc, Zs (but the space), Zl, Zp, Cf, Cs, Co, and the noncharacters.
    static constexpr Range NOT_PRINTABLE[] = {
        {0x7F, 0xA0},       {0xAD, 0xAD},       {0x600, 0x605},     {0x61C, 0x61C},
        {0x6DD, 0x6DD},     {0x70F, 0x70F},     {0x890, 0x891},     {0x8E2, 0x8E2},
        {0x1680, 0x1680},   {0x180E, 0x180E},   {0x2000, 0x200F},   {0x2028, 0x202F},
        {0x205F, 0x2064},   {0x2066, 0x206F},   {0x3000, 0x3000},   {0xD800, 0xF8FF},
        {0xFDD0, 0xFDEF},   {0xFEFF, 0xFEFF},   {0xFFF9, 0xFFFB},   {0x110BD, 0x110BD},
        {0x110CD, 0x110CD}, {0x13430, 0x1343F}, {0x1BCA0, 0x1BCA3}, {0x1D173, 0x1D17A},
        {0xE0001, 0xE0001}, {0xE0020, 0xE007F}, {0xF0000, 0x10FFFF},
    };
    if ((c & 0xFFFE) == 0xFFFE) { // U+xFFFE and U+xFFFF in every plane
        return false;
    }
    for (const Range& r : NOT_PRINTABLE) {
        if (c < r.first) {
            return true;
        }
        if (c <= r.last) {
            return false;
        }
    }
    return true;
}

/// The code point at text[at] (UTF-8) and its length in bytes; length 0 for a byte that
/// does not start a valid sequence.
std::pair<char32_t, std::size_t> decode(std::string_view text, std::size_t at) {
    const auto byte = [&](std::size_t k) { return static_cast<unsigned char>(text[at + k]); };
    const unsigned char b0 = byte(0);
    std::size_t length = 0;
    char32_t c = 0;
    char32_t minimum = 0;
    if (b0 < 0x80) {
        return {b0, 1};
    } else if ((b0 & 0xE0) == 0xC0) {
        length = 2;
        c = b0 & 0x1F;
        minimum = 0x80;
    } else if ((b0 & 0xF0) == 0xE0) {
        length = 3;
        c = b0 & 0x0F;
        minimum = 0x800;
    } else if ((b0 & 0xF8) == 0xF0) {
        length = 4;
        c = b0 & 0x07;
        minimum = 0x10000;
    } else {
        return {0, 0};
    }
    if (at + length > text.size()) {
        return {0, 0};
    }
    for (std::size_t k = 1; k < length; ++k) {
        if ((byte(k) & 0xC0) != 0x80) {
            return {0, 0};
        }
        c = (c << 6) | (byte(k) & 0x3F);
    }
    if (c < minimum || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
        return {0, 0};
    }
    return {c, length};
}

std::string hex(char32_t value, int digits) {
    static constexpr char HEX[] = "0123456789abcdef";
    std::string out(static_cast<std::size_t>(digits), '0');
    for (int k = digits - 1; k >= 0; --k) {
        out[static_cast<std::size_t>(k)] = HEX[value & 0xF];
        value >>= 4;
    }
    return out;
}

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

std::string_view trimmed(std::string_view text) {
    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

/// Reads digits with single underscores between them at text[at], appending them to out.
/// The number of digits read (0: none, or a misplaced underscore).
std::size_t digit_part(std::string_view text, std::size_t& at, std::string& out) {
    std::size_t count = 0;
    while (at < text.size()) {
        if (is_digit(text[at])) {
            out += text[at++];
            ++count;
        } else if (text[at] == '_' && count > 0 && at + 1 < text.size() &&
                   is_digit(text[at + 1])) {
            ++at;
        } else {
            break;
        }
    }
    return count;
}

bool equals_lower(std::string_view text, std::string_view lower) {
    if (text.size() != lower.size()) {
        return false;
    }
    for (std::size_t k = 0; k < text.size(); ++k) {
        const char c = text[k] >= 'A' && text[k] <= 'Z' ? static_cast<char>(text[k] - 'A' + 'a')
                                                        : text[k];
        if (c != lower[k]) {
            return false;
        }
    }
    return true;
}

/// The first code point of each run of ten decimal digits 0-9 outside ASCII, from Python
/// 3.14's Unicode database (16.0.0): the characters str.isdecimal() takes.
constexpr char32_t DIGIT_ZEROS[] = {
    0x660,   0x6F0,   0x7C0,   0x966,   0x9E6,   0xA66,   0xAE6,   0xB66,   0xBE6,   0xC66,
    0xCE6,   0xD66,   0xDE6,   0xE50,   0xED0,   0xF20,   0x1040,  0x1090,  0x17E0,  0x1810,
    0x1946,  0x19D0,  0x1A80,  0x1A90,  0x1B50,  0x1BB0,  0x1C40,  0x1C50,  0xA620,  0xA8D0,
    0xA900,  0xA9D0,  0xA9F0,  0xAA50,  0xABF0,  0xFF10,  0x104A0, 0x10D30, 0x10D40, 0x11066,
    0x110F0, 0x11136, 0x111D0, 0x112F0, 0x11450, 0x114D0, 0x11650, 0x116C0, 0x116D0, 0x116DA,
    0x11730, 0x118E0, 0x11950, 0x11BF0, 0x11C50, 0x11D50, 0x11DA0, 0x11F50, 0x16130, 0x16A60,
    0x16AC0, 0x16B50, 0x16D70, 0x1CCF0, 0x1D7CE, 0x1D7D8, 0x1D7E2, 0x1D7EC, 0x1D7F6, 0x1E140,
    0x1E2F0, 0x1E4F0, 0x1E5F1, 0x1E950, 0x1FBF0};

/// Whitespace outside ASCII (str.isspace()).
bool is_wide_space(char32_t c) {
    return c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/// text as float() and int() read it (CPython's _PyUnicode_TransformDecimalAndSpaceToASCII):
/// decimal digits of any script as ASCII digits, whitespace outside ASCII as spaces.
/// Nothing when it holds any other character from DEL up (or a byte that is not UTF-8).
std::optional<std::string> number_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t at = 0; at < text.size();) {
        const auto [c, length] = decode(text, at);
        if (length == 0) {
            return std::nullopt;
        }
        at += length;
        if (c < 0x7F) {
            out += static_cast<char>(c);
            continue;
        }
        if (is_wide_space(c)) {
            out += ' ';
            continue;
        }
        const auto zero = std::find_if(std::begin(DIGIT_ZEROS), std::end(DIGIT_ZEROS),
                                       [c](char32_t z) { return c >= z && c < z + 10; });
        if (zero == std::end(DIGIT_ZEROS)) {
            return std::nullopt;
        }
        out += static_cast<char>('0' + (c - *zero));
    }
    return out;
}

} // namespace

std::string repr(std::string_view text) {
    const bool single = text.find('\'') != std::string_view::npos;
    const bool double_ = text.find('"') != std::string_view::npos;
    const char quote = single && !double_ ? '"' : '\'';
    std::string out(1, quote);
    for (std::size_t at = 0; at < text.size();) {
        const auto [c, length] = decode(text, at);
        if (length == 0) {
            out += "\\x" + hex(static_cast<unsigned char>(text[at]), 2);
            ++at;
            continue;
        }
        if (c == static_cast<char32_t>(quote) || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c == '\t') {
            out += "\\t";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c < 0x20 || c == 0x7F) {
            out += "\\x" + hex(c, 2);
        } else if (c < 0x7F || printable(c)) {
            out += text.substr(at, length);
        } else if (c <= 0xFF) {
            out += "\\x" + hex(c, 2);
        } else if (c <= 0xFFFF) {
            out += "\\u" + hex(c, 4);
        } else {
            out += "\\U" + hex(c, 8);
        }
        at += length;
    }
    out += quote;
    return out;
}

std::optional<double> parse_float(std::string_view text) {
    const std::optional<std::string> ascii = number_text(text);
    if (!ascii) {
        return std::nullopt;
    }
    text = trimmed(*ascii);
    bool negative = false;
    std::string_view body = text;
    if (!body.empty() && (body.front() == '+' || body.front() == '-')) {
        negative = body.front() == '-';
        body.remove_prefix(1);
    }
    if (equals_lower(body, "inf") || equals_lower(body, "infinity")) {
        return negative ? -std::numeric_limits<double>::infinity()
                        : std::numeric_limits<double>::infinity();
    }
    if (equals_lower(body, "nan")) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    std::string clean;
    std::size_t at = 0;
    std::size_t mantissa = digit_part(body, at, clean);
    if (at < body.size() && body[at] == '.') {
        clean += body[at++];
        mantissa += digit_part(body, at, clean);
    }
    if (mantissa == 0) {
        return std::nullopt;
    }
    if (at < body.size() && (body[at] == 'e' || body[at] == 'E')) {
        clean += 'e';
        ++at;
        if (at < body.size() && (body[at] == '+' || body[at] == '-')) {
            clean += body[at++];
        }
        if (digit_part(body, at, clean) == 0) {
            return std::nullopt;
        }
    }
    if (at != body.size()) {
        return std::nullopt;
    }
    double value = 0.0;
    const auto result = double_from_chars(clean.data(), clean.data() + clean.size(), value);
    if (result.ec == std::errc::result_out_of_range) {
        // Too large is inf, too small is 0, as in Python. The number is 0.d... times ten
        // to the power `magnitude`.
        const std::size_t e = clean.find('e');
        long long exponent = 0;
        if (e != std::string::npos) {
            std::from_chars(clean.data() + e + (clean[e + 1] == '+' ? 2 : 1),
                            clean.data() + clean.size(), exponent);
        }
        const std::string digits = clean.substr(0, e);
        std::size_t point = digits.find('.');
        if (point == std::string::npos) {
            point = digits.size();
        }
        const std::size_t first = digits.find_first_not_of("0.");
        long long magnitude = exponent;
        if (first != std::string::npos) {
            magnitude += first < point ? static_cast<long long>(point - first)
                                       : -static_cast<long long>(first - point - 1);
        }
        value = magnitude > 0 ? std::numeric_limits<double>::infinity() : 0.0;
    } else if (result.ec != std::errc() || result.ptr != clean.data() + clean.size()) {
        return std::nullopt;
    }
    return negative ? -value : value;
}

std::optional<std::int64_t> parse_int(std::string_view text) {
    const std::optional<std::string> ascii = number_text(text);
    if (!ascii) {
        return std::nullopt;
    }
    text = trimmed(*ascii);
    bool negative = false;
    if (!text.empty() && (text.front() == '+' || text.front() == '-')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }
    std::string clean = negative ? "-" : "";
    std::size_t at = 0;
    if (digit_part(text, at, clean) == 0 || at != text.size()) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    const auto result = std::from_chars(clean.data(), clean.data() + clean.size(), value);
    if (result.ec != std::errc() || result.ptr != clean.data() + clean.size()) {
        return std::nullopt;
    }
    return value;
}

} // namespace mapglobe::py
