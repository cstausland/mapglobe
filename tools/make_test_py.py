"""Writes MapGlobe's tests/test_py.cpp: expected values from Python itself.

Run with Python 3.14, from anywhere: py -3.14 -B tools/make_test_py.py
(an argument writes the file elsewhere)."""
import os
import sys
import unicodedata

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = (sys.argv[1] if len(sys.argv) > 1
       else os.path.join(HERE, "tests", "test_py.cpp"))

floats = [0.0, -0.0, 1.0, -2.5, 0.1, 1 / 3, 100.0, 1e15, 1234567890123456.0, 1e16, 1.5e16,
          12345678901234567.0, 0.0001, 0.00012345, 1e-05, 1.5e-07, 5e-324,
          1.7976931348623157e308, 2.0 ** 53, 123.456, 6378137.0, 20037508.342789244,
          -89.9999999999, 1e22, 1e100, 1e-100, 9.999999999999999e15]


def cstr(s):
    """A C++ string literal of s's UTF-8 bytes."""
    out = '"'
    for b in s.encode("utf-8", "surrogatepass"):
        if b == 0x22:
            out += '\\"'
        elif b == 0x5C:
            out += "\\\\"
        elif 0x20 <= b < 0x7F:
            out += chr(b)
        else:
            out += '\\x%02x""' % b
    return out + '"'


def view(s):
    return "std::string_view(%s, %d)" % (cstr(s), len(s.encode("utf-8", "surrogatepass")))


repr_floats = []
for f in floats:
    repr_floats.append('    CHECK(py::repr(%s) == "%s");' % (repr(f), repr(f)))

strings = ["", "abc", "it's", 'say "hi"', "both ' and \"", "back\\slash", "tab\there",
           "line\nend\r", "\x00\x1f\x7f", "æøå ÆØÅ", " nbsp",
           "soft­hyphen", "  ", "﻿bom", "emoji \U0001F600", "private",
           "\U000e0041tag", "ź", "​", "EPSG:x", "\x80\x9f"]
repr_strings = []
for s in strings:
    repr_strings.append("    CHECK(py::repr(%s) == %s);" % (view(s), cstr(repr(s))))
# Bytes that are not UTF-8 (Python's str cannot hold them): written as \xhh
repr_strings.append("    CHECK(py::repr(std::string_view(\"a\\xff\\xc3\" \"b\", 4)) == %s);"
                    % cstr("'a\\xff\\xc3b'"))

float_texts = ["1", " 2.5 ", "-3", "+4.", ".5", "1e3", "1E-3", "1_000.5", "1_0e1_0", "inf",
               "-Infinity", "nan", "NaN", "1e400", "-1e400", "1e-400", "-1e-400",
               "0.00000000000000000000000000000000000000000000000000000000001e-300",
               "123456789012345678901234567890e300", "abc", "", " ", "1__0", "_1", "1_", "1.e",
               "e5", ".", "+", "1 2", "0x10", "1e", "--1", "1.5_"]
parse_floats = []
for t in float_texts:
    try:
        v = float(t)
    except ValueError:
        parse_floats.append("    CHECK_FALSE(py::parse_float(%s).has_value());" % cstr(t))
        continue
    if v != v:
        parse_floats.append("    CHECK(std::isnan(*py::parse_float(%s)));" % cstr(t))
    elif v in (float("inf"), float("-inf")):
        parse_floats.append("    CHECK(py::parse_float(%s) == %sINFINITY);"
                            % (cstr(t), "-" if v < 0 else ""))
    else:
        sign = "-" if str(v).startswith("-") else ""
        parse_floats.append("    CHECK(py::parse_float(%s) == %s);" % (cstr(t), repr(v)))
        if v == 0:
            parse_floats.append("    CHECK(std::signbit(*py::parse_float(%s)) == %s);"
                                % (cstr(t), "true" if sign else "false"))

general_values = [0.0, -0.0, 1.0, -2.5, 0.1, 1 / 3, 100.0, 123456.0, 1234567.0, 999999.5,
                  9999995.0, 0.0001, 0.00001234, 1e-05, 1e16, 1e100, -1e-300, 5e-324,
                  1.7976931348623157e308, 2.5, 0.5, 1.5, 12.5, 0.000125, 1e22, 6378137.0]
generals = []
for v in general_values:
    for precision in (6, 1, 3, 17):
        generals.append('    CHECK(py::general(%r, %d) == "%s");' % (v, precision, format(v, ".%dg" % precision)))
generals.append('    CHECK(py::general(2.5) == "%s");' % format(2.5, "g"))
generals.append('    CHECK(py::general(1.0, 0) == "%s");' % format(1.0, ".0g"))



def cbytes(data):
    """A C++ string literal of bytes, every byte outside printable ASCII escaped."""
    out = '"'
    for b in data:
        if 0x20 <= b < 0x7F and b not in (0x22, 0x5C):
            out += chr(b)
        else:
            out += '\\x%02x""' % b
    return out + '"'


# float() and int() of text outside ASCII: any script's digits, Unicode's whitespace
FLOATS = ["١٢.٥", "　 1  ", "1\x85", "１e３", "\U0001D7CE.5",
          "-१_२", " -2 ",
          "١٢٣٤٥٦٧٨٩٠", "1\x1c", "\x7f1",
          "1²", "½", "1​", "inｆ", "०.०१e२"]
INTS = ["１０", " -7　", "๑๒", "\U0001E950\U0001E951", "1²",
        "١_٢"]
unicode_parses = []
for text in FLOATS:
    try:
        value = float(text)
        unicode_parses.append("    CHECK(py::parse_float(%s) == %r);"
                              % (cbytes(text.encode("utf-8")), value))
    except ValueError:
        unicode_parses.append("    CHECK_FALSE(py::parse_float(%s).has_value());"
                              % cbytes(text.encode("utf-8")))
unicode_parses.append("    CHECK_FALSE(py::parse_float(%s).has_value()); // not UTF-8"
                      % cbytes(b"1\xff"))
for text in INTS:
    try:
        value = int(text)
        unicode_parses.append("    CHECK(py::parse_int(%s) == %dLL);"
                              % (cbytes(text.encode("utf-8")), value))
    except ValueError:
        unicode_parses.append("    CHECK_FALSE(py::parse_int(%s).has_value());"
                              % cbytes(text.encode("utf-8")))

int_texts = ["3857", " 3857 ", "+12", "-7", "1_000", "3.0", "", "x", "1__0", "_1",
             "9223372036854775807", "99999999999999999999"]
parse_ints = []
for t in int_texts:
    try:
        v = int(t)
    except ValueError:
        parse_ints.append("    CHECK_FALSE(py::parse_int(%s).has_value());" % cstr(t))
        continue
    if abs(v) > 2 ** 63 - 1:
        parse_ints.append("    CHECK_FALSE(py::parse_int(%s).has_value()); // not 64 bits"
                          % cstr(t))
    else:
        parse_ints.append("    CHECK(py::parse_int(%s) == %dLL);" % (cstr(t), v))

# round(x, ndigits), also negative ndigits (tens and hundreds)
round_args = [(1234.5, -2), (1250.0, -2), (1350.0, -2), (1250.0000001, -2), (-1250.0, -2),
              (-49.9, -2), (49.9, -2), (50.0, -2), (150.0, -2), (5000000000000001.0, -1),
              (123456789.0, -7), (0.4, -1), (9.9e307, -308), (1e308, -309), (-1e308, -320),
              (2.5e22, -22), (3.5e22, -22), (1.5, -1), (1e300, -299), (12345.678, -3),
              (0.0, -3), (-0.0, -3), (6.5, 0), (7.5, 0), (5e-324, 329), (5e-324, 323),
              (5e-324, 324), (0.5, 400), (-5.5, -1), (-15.0, -1), (4.4e-05, 5),
              (1.23456789e-200, 205), (1.7e308, -308)]
rounds = []
for x, n in round_args:
    try:
        rounds.append("    CHECK(same(py::round(%r, %d), %r));" % (x, n, round(x, n)))
    except OverflowError as failure:
        rounds.append('    CHECK_THROWS_WITH_AS(py::round(%r, %d), "%s",\n'
                      '                         std::overflow_error);' % (x, n, failure))

SOURCE = """// Python's repr, g format, round(), float() and int() (py.hpp). The expected values were
// written by Python 3.14 itself.

#include <mapglobe/core/py.hpp>

#include <doctest/doctest.h>

#include <cmath>
#include <stdexcept>
#include <string_view>

namespace py = mapglobe::py;

TEST_CASE("py::repr of floats is Python's") {
%s
    CHECK(py::repr(std::nan("")) == "nan");
    CHECK(py::repr(INFINITY) == "inf");
    CHECK(py::repr(-INFINITY) == "-inf");
}

TEST_CASE("py::repr of strings is Python's") {
%s
}

TEST_CASE("py::general is Python's g format") {
%s
    CHECK(py::general(std::nan("")) == "nan");
    CHECK(py::general(-std::nan("")) == "nan");
    CHECK(py::general(INFINITY, 3) == "inf");
    CHECK(py::general(-INFINITY) == "-inf");
}

TEST_CASE("py::parse_float reads what float() reads") {
%s
}

TEST_CASE("py::parse_float and parse_int read digits and spaces outside ASCII as Python") {
    // Written by Python %s (Unicode %s): float() and int() take any script's decimal
    // digits and Unicode's whitespace (not U+001C-U+001F, not U+200B).
%s
}

TEST_CASE("py::parse_int reads what int() reads") {
%s
}

namespace {

/// The same double, the sign of a zero included.
bool same(double a, double b) {
    return a == b && std::signbit(a) == std::signbit(b);
}

} // namespace

TEST_CASE("py::round is Python's round(), also to tens and hundreds") {
%s
}
""" % ("\n".join(repr_floats), "\n".join(repr_strings), "\n".join(generals),
       "\n".join(parse_floats), ".".join(sys.version.split()[0].split(".")[:2]),
       unicodedata.unidata_version, "\n".join(unicode_parses), "\n".join(parse_ints),
       "\n".join(rounds))

with open(OUT, "w", encoding="utf-8", newline="\n") as f:
    f.write(SOURCE)
