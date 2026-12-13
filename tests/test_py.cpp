// Python's repr, g format, round(), float() and int() (py.hpp). The expected values were
// written by Python 3.14 itself.

#include <mapglobe/core/py.hpp>

#include <doctest/doctest.h>

#include <clocale>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

namespace py = mapglobe::py;

TEST_CASE("py::repr of floats is Python's") {
    CHECK(py::repr(0.0) == "0.0");
    CHECK(py::repr(-0.0) == "-0.0");
    CHECK(py::repr(1.0) == "1.0");
    CHECK(py::repr(-2.5) == "-2.5");
    CHECK(py::repr(0.1) == "0.1");
    CHECK(py::repr(0.3333333333333333) == "0.3333333333333333");
    CHECK(py::repr(100.0) == "100.0");
    CHECK(py::repr(1000000000000000.0) == "1000000000000000.0");
    CHECK(py::repr(1234567890123456.0) == "1234567890123456.0");
    CHECK(py::repr(1e+16) == "1e+16");
    CHECK(py::repr(1.5e+16) == "1.5e+16");
    CHECK(py::repr(1.2345678901234568e+16) == "1.2345678901234568e+16");
    CHECK(py::repr(0.0001) == "0.0001");
    CHECK(py::repr(0.00012345) == "0.00012345");
    CHECK(py::repr(1e-05) == "1e-05");
    CHECK(py::repr(1.5e-07) == "1.5e-07");
    CHECK(py::repr(5e-324) == "5e-324");
    CHECK(py::repr(1.7976931348623157e+308) == "1.7976931348623157e+308");
    CHECK(py::repr(9007199254740992.0) == "9007199254740992.0");
    CHECK(py::repr(123.456) == "123.456");
    CHECK(py::repr(6378137.0) == "6378137.0");
    CHECK(py::repr(20037508.342789244) == "20037508.342789244");
    CHECK(py::repr(-89.9999999999) == "-89.9999999999");
    CHECK(py::repr(1e+22) == "1e+22");
    CHECK(py::repr(1e+100) == "1e+100");
    CHECK(py::repr(1e-100) == "1e-100");
    CHECK(py::repr(1e+16) == "1e+16");
    CHECK(py::repr(std::nan("")) == "nan");
    CHECK(py::repr(INFINITY) == "inf");
    CHECK(py::repr(-INFINITY) == "-inf");
}

TEST_CASE("py::repr of strings is Python's") {
    CHECK(py::repr(std::string_view("", 0)) == "''");
    CHECK(py::repr(std::string_view("abc", 3)) == "'abc'");
    CHECK(py::repr(std::string_view("it's", 4)) == "\"it's\"");
    CHECK(py::repr(std::string_view("say \"hi\"", 8)) == "'say \"hi\"'");
    CHECK(py::repr(std::string_view("both ' and \"", 12)) == "'both \\' and \"'");
    CHECK(py::repr(std::string_view("back\\slash", 10)) == "'back\\\\slash'");
    CHECK(py::repr(std::string_view("tab\x09""here", 8)) == "'tab\\there'");
    CHECK(py::repr(std::string_view("line\x0a""end\x0d""", 9)) == "'line\\nend\\r'");
    CHECK(py::repr(std::string_view("\x00""\x1f""\x7f""", 3)) == "'\\x00\\x1f\\x7f'");
    CHECK(py::repr(std::string_view("\xc3""\xa6""\xc3""\xb8""\xc3""\xa5"" \xc3""\x86""\xc3""\x98""\xc3""\x85""", 13)) == "'\xc3""\xa6""\xc3""\xb8""\xc3""\xa5"" \xc3""\x86""\xc3""\x98""\xc3""\x85""'");
    CHECK(py::repr(std::string_view("\xc2""\xa0""nbsp", 6)) == "'\\xa0nbsp'");
    CHECK(py::repr(std::string_view("soft\xc2""\xad""hyphen", 12)) == "'soft\\xadhyphen'");
    CHECK(py::repr(std::string_view("\xe2""\x80""\xa8""\xe2""\x80""\xa9""", 6)) == "'\\u2028\\u2029'");
    CHECK(py::repr(std::string_view("\xef""\xbb""\xbf""bom", 6)) == "'\\ufeffbom'");
    CHECK(py::repr(std::string_view("emoji \xf0""\x9f""\x98""\x80""", 10)) == "'emoji \xf0""\x9f""\x98""\x80""'");
    CHECK(py::repr(std::string_view("\xee""\x80""\x80""private", 10)) == "'\\ue000private'");
    CHECK(py::repr(std::string_view("\xf3""\xa0""\x81""\x81""tag", 7)) == "'\\U000e0041tag'");
    CHECK(py::repr(std::string_view("z\xcc""\x81""", 3)) == "'z\xcc""\x81""'");
    CHECK(py::repr(std::string_view("\xe2""\x80""\x8b""", 3)) == "'\\u200b'");
    CHECK(py::repr(std::string_view("EPSG:x", 6)) == "'EPSG:x'");
    CHECK(py::repr(std::string_view("\xc2""\x80""\xc2""\x9f""", 4)) == "'\\x80\\x9f'");
    CHECK(py::repr(std::string_view("a\xff\xc3" "b", 4)) == "'a\\xff\\xc3b'");
}

TEST_CASE("py::fixed is Python's f format") {
    CHECK(py::fixed(2.5, 1) == "2.5");
    CHECK(py::fixed(0.125, 2) == "0.12"); // a half of the exact binary value, to even
    CHECK(py::fixed(0.375, 2) == "0.38");
    CHECK(py::fixed(-0.0, 1) == "-0.0");
    CHECK(py::fixed(1e+22, 0) == "10000000000000000000000");
    CHECK(py::fixed(1.5, 0) == "2");
    CHECK(py::fixed(2.5, 0) == "2");
    CHECK(py::fixed(-0.4, 0) == "-0");
    CHECK(py::fixed(5e-324, 3) == "0.000");
    CHECK(py::fixed(123.456, 0) == "123");
    CHECK(py::fixed(-1234.5678, 2) == "-1234.57");
    CHECK(py::fixed(0.1, 20) == "0.10000000000000000555");
    CHECK(py::fixed(1.7976931348623157e+308, 0) ==
          "17976931348623157081452742373170435679807056752584499659891747680315726078002853876058"
          "95586327668781715404589535143824642343213268894641827684675467035375169860499105765512"
          "82076245490090389328944075868508455133942304583236903222948165808559332123348274797826"
          "204144723168738177180919299881250404026184124858368");
    CHECK(py::fixed(std::nan(""), 1) == "nan");
    CHECK(py::fixed(-std::nan(""), 2) == "nan");
    CHECK(py::fixed(INFINITY, 1) == "inf");
    CHECK(py::fixed(-INFINITY, 0) == "-inf");
}

TEST_CASE("py::general is Python's g format") {
    CHECK(py::general(0.0, 6) == "0");
    CHECK(py::general(0.0, 1) == "0");
    CHECK(py::general(0.0, 3) == "0");
    CHECK(py::general(0.0, 17) == "0");
    CHECK(py::general(-0.0, 6) == "-0");
    CHECK(py::general(-0.0, 1) == "-0");
    CHECK(py::general(-0.0, 3) == "-0");
    CHECK(py::general(-0.0, 17) == "-0");
    CHECK(py::general(1.0, 6) == "1");
    CHECK(py::general(1.0, 1) == "1");
    CHECK(py::general(1.0, 3) == "1");
    CHECK(py::general(1.0, 17) == "1");
    CHECK(py::general(-2.5, 6) == "-2.5");
    CHECK(py::general(-2.5, 1) == "-2");
    CHECK(py::general(-2.5, 3) == "-2.5");
    CHECK(py::general(-2.5, 17) == "-2.5");
    CHECK(py::general(0.1, 6) == "0.1");
    CHECK(py::general(0.1, 1) == "0.1");
    CHECK(py::general(0.1, 3) == "0.1");
    CHECK(py::general(0.1, 17) == "0.10000000000000001");
    CHECK(py::general(0.3333333333333333, 6) == "0.333333");
    CHECK(py::general(0.3333333333333333, 1) == "0.3");
    CHECK(py::general(0.3333333333333333, 3) == "0.333");
    CHECK(py::general(0.3333333333333333, 17) == "0.33333333333333331");
    CHECK(py::general(100.0, 6) == "100");
    CHECK(py::general(100.0, 1) == "1e+02");
    CHECK(py::general(100.0, 3) == "100");
    CHECK(py::general(100.0, 17) == "100");
    CHECK(py::general(123456.0, 6) == "123456");
    CHECK(py::general(123456.0, 1) == "1e+05");
    CHECK(py::general(123456.0, 3) == "1.23e+05");
    CHECK(py::general(123456.0, 17) == "123456");
    CHECK(py::general(1234567.0, 6) == "1.23457e+06");
    CHECK(py::general(1234567.0, 1) == "1e+06");
    CHECK(py::general(1234567.0, 3) == "1.23e+06");
    CHECK(py::general(1234567.0, 17) == "1234567");
    CHECK(py::general(999999.5, 6) == "1e+06");
    CHECK(py::general(999999.5, 1) == "1e+06");
    CHECK(py::general(999999.5, 3) == "1e+06");
    CHECK(py::general(999999.5, 17) == "999999.5");
    CHECK(py::general(9999995.0, 6) == "1e+07");
    CHECK(py::general(9999995.0, 1) == "1e+07");
    CHECK(py::general(9999995.0, 3) == "1e+07");
    CHECK(py::general(9999995.0, 17) == "9999995");
    CHECK(py::general(0.0001, 6) == "0.0001");
    CHECK(py::general(0.0001, 1) == "0.0001");
    CHECK(py::general(0.0001, 3) == "0.0001");
    CHECK(py::general(0.0001, 17) == "0.0001");
    CHECK(py::general(1.234e-05, 6) == "1.234e-05");
    CHECK(py::general(1.234e-05, 1) == "1e-05");
    CHECK(py::general(1.234e-05, 3) == "1.23e-05");
    CHECK(py::general(1.234e-05, 17) == "1.234e-05");
    CHECK(py::general(1e-05, 6) == "1e-05");
    CHECK(py::general(1e-05, 1) == "1e-05");
    CHECK(py::general(1e-05, 3) == "1e-05");
    CHECK(py::general(1e-05, 17) == "1.0000000000000001e-05");
    CHECK(py::general(1e+16, 6) == "1e+16");
    CHECK(py::general(1e+16, 1) == "1e+16");
    CHECK(py::general(1e+16, 3) == "1e+16");
    CHECK(py::general(1e+16, 17) == "10000000000000000");
    CHECK(py::general(1e+100, 6) == "1e+100");
    CHECK(py::general(1e+100, 1) == "1e+100");
    CHECK(py::general(1e+100, 3) == "1e+100");
    CHECK(py::general(1e+100, 17) == "1e+100");
    CHECK(py::general(-1e-300, 6) == "-1e-300");
    CHECK(py::general(-1e-300, 1) == "-1e-300");
    CHECK(py::general(-1e-300, 3) == "-1e-300");
    CHECK(py::general(-1e-300, 17) == "-1e-300");
    CHECK(py::general(5e-324, 6) == "4.94066e-324");
    CHECK(py::general(5e-324, 1) == "5e-324");
    CHECK(py::general(5e-324, 3) == "4.94e-324");
    CHECK(py::general(5e-324, 17) == "4.9406564584124654e-324");
    CHECK(py::general(1.7976931348623157e+308, 6) == "1.79769e+308");
    CHECK(py::general(1.7976931348623157e+308, 1) == "2e+308");
    CHECK(py::general(1.7976931348623157e+308, 3) == "1.8e+308");
    CHECK(py::general(1.7976931348623157e+308, 17) == "1.7976931348623157e+308");
    CHECK(py::general(2.5, 6) == "2.5");
    CHECK(py::general(2.5, 1) == "2");
    CHECK(py::general(2.5, 3) == "2.5");
    CHECK(py::general(2.5, 17) == "2.5");
    CHECK(py::general(0.5, 6) == "0.5");
    CHECK(py::general(0.5, 1) == "0.5");
    CHECK(py::general(0.5, 3) == "0.5");
    CHECK(py::general(0.5, 17) == "0.5");
    CHECK(py::general(1.5, 6) == "1.5");
    CHECK(py::general(1.5, 1) == "2");
    CHECK(py::general(1.5, 3) == "1.5");
    CHECK(py::general(1.5, 17) == "1.5");
    CHECK(py::general(12.5, 6) == "12.5");
    CHECK(py::general(12.5, 1) == "1e+01");
    CHECK(py::general(12.5, 3) == "12.5");
    CHECK(py::general(12.5, 17) == "12.5");
    CHECK(py::general(0.000125, 6) == "0.000125");
    CHECK(py::general(0.000125, 1) == "0.0001");
    CHECK(py::general(0.000125, 3) == "0.000125");
    CHECK(py::general(0.000125, 17) == "0.000125");
    CHECK(py::general(1e+22, 6) == "1e+22");
    CHECK(py::general(1e+22, 1) == "1e+22");
    CHECK(py::general(1e+22, 3) == "1e+22");
    CHECK(py::general(1e+22, 17) == "1e+22");
    CHECK(py::general(6378137.0, 6) == "6.37814e+06");
    CHECK(py::general(6378137.0, 1) == "6e+06");
    CHECK(py::general(6378137.0, 3) == "6.38e+06");
    CHECK(py::general(6378137.0, 17) == "6378137");
    CHECK(py::general(2.5) == "2.5");
    CHECK(py::general(1.0, 0) == "1");
    CHECK(py::general(std::nan("")) == "nan");
    CHECK(py::general(-std::nan("")) == "nan");
    CHECK(py::general(INFINITY, 3) == "inf");
    CHECK(py::general(-INFINITY) == "-inf");
}

TEST_CASE("py::parse_float reads what float() reads") {
    CHECK(py::parse_float("1") == 1.0);
    CHECK(py::parse_float(" 2.5 ") == 2.5);
    CHECK(py::parse_float("-3") == -3.0);
    CHECK(py::parse_float("+4.") == 4.0);
    CHECK(py::parse_float(".5") == 0.5);
    CHECK(py::parse_float("1e3") == 1000.0);
    CHECK(py::parse_float("1E-3") == 0.001);
    CHECK(py::parse_float("1_000.5") == 1000.5);
    CHECK(py::parse_float("1_0e1_0") == 100000000000.0);
    CHECK(py::parse_float("inf") == INFINITY);
    CHECK(py::parse_float("-Infinity") == -INFINITY);
    CHECK(std::isnan(*py::parse_float("nan")));
    CHECK(std::isnan(*py::parse_float("NaN")));
    CHECK(py::parse_float("1e400") == INFINITY);
    CHECK(py::parse_float("-1e400") == -INFINITY);
    CHECK(py::parse_float("1e-400") == 0.0);
    CHECK(std::signbit(*py::parse_float("1e-400")) == false);
    CHECK(py::parse_float("-1e-400") == -0.0);
    CHECK(std::signbit(*py::parse_float("-1e-400")) == true);
    CHECK(py::parse_float("0.00000000000000000000000000000000000000000000000000000000001e-300") == 0.0);
    CHECK(std::signbit(*py::parse_float("0.00000000000000000000000000000000000000000000000000000000001e-300")) == false);
    CHECK(py::parse_float("123456789012345678901234567890e300") == INFINITY);
    CHECK_FALSE(py::parse_float("abc").has_value());
    CHECK_FALSE(py::parse_float("").has_value());
    CHECK_FALSE(py::parse_float(" ").has_value());
    CHECK_FALSE(py::parse_float("1__0").has_value());
    CHECK_FALSE(py::parse_float("_1").has_value());
    CHECK_FALSE(py::parse_float("1_").has_value());
    CHECK_FALSE(py::parse_float("1.e").has_value());
    CHECK_FALSE(py::parse_float("e5").has_value());
    CHECK_FALSE(py::parse_float(".").has_value());
    CHECK_FALSE(py::parse_float("+").has_value());
    CHECK_FALSE(py::parse_float("1 2").has_value());
    CHECK_FALSE(py::parse_float("0x10").has_value());
    CHECK_FALSE(py::parse_float("1e").has_value());
    CHECK_FALSE(py::parse_float("--1").has_value());
    CHECK_FALSE(py::parse_float("1.5_").has_value());
}

TEST_CASE("py::parse_float and parse_int read digits and spaces outside ASCII as Python") {
    // Written by Python 3.14 (Unicode 16.0.0): float() and int() take any script's decimal
    // digits and Unicode's whitespace (not U+001C-U+001F, not U+200B).
    CHECK(py::parse_float("\xd9""\xa1""\xd9""\xa2"".\xd9""\xa5""") == 12.5);
    CHECK(py::parse_float("\xe3""\x80""\x80"" 1 \xc2""\xa0""") == 1.0);
    CHECK(py::parse_float("1\xc2""\x85""") == 1.0);
    CHECK(py::parse_float("\xef""\xbc""\x91""e\xef""\xbc""\x93""") == 1000.0);
    CHECK(py::parse_float("\xf0""\x9d""\x9f""\x8e"".5") == 0.5);
    CHECK(py::parse_float("-\xe0""\xa5""\xa7""_\xe0""\xa5""\xa8""") == -12.0);
    CHECK(py::parse_float("\xe2""\x80""\xa8""-2\xe2""\x80""\xa9""") == -2.0);
    CHECK(py::parse_float("\xd9""\xa1""\xd9""\xa2""\xd9""\xa3""\xd9""\xa4""\xd9""\xa5""\xd9""\xa6""\xd9""\xa7""\xd9""\xa8""\xd9""\xa9""\xd9""\xa0""") == 1234567890.0);
    CHECK_FALSE(py::parse_float("1\x1c""").has_value());
    CHECK_FALSE(py::parse_float("\x7f""1").has_value());
    CHECK_FALSE(py::parse_float("1\xc2""\xb2""").has_value());
    CHECK_FALSE(py::parse_float("\xc2""\xbd""").has_value());
    CHECK_FALSE(py::parse_float("1\xe2""\x80""\x8b""").has_value());
    CHECK_FALSE(py::parse_float("in\xef""\xbd""\x86""").has_value());
    CHECK(py::parse_float("\xe0""\xa5""\xa6"".\xe0""\xa5""\xa6""\xe0""\xa5""\xa7""e\xe0""\xa5""\xa8""") == 1.0);
    CHECK_FALSE(py::parse_float("1\xff""").has_value()); // not UTF-8
    CHECK(py::parse_int("\xef""\xbc""\x91""\xef""\xbc""\x90""") == 10LL);
    CHECK(py::parse_int("\xc2""\xa0""-7\xe3""\x80""\x80""") == -7LL);
    CHECK(py::parse_int("\xe0""\xb9""\x91""\xe0""\xb9""\x92""") == 12LL);
    CHECK(py::parse_int("\xf0""\x9e""\xa5""\x90""\xf0""\x9e""\xa5""\x91""") == 1LL);
    CHECK_FALSE(py::parse_int("1\xc2""\xb2""").has_value());
    CHECK(py::parse_int("\xd9""\xa1""_\xd9""\xa2""") == 12LL);
}

TEST_CASE("py::parse_int reads what int() reads") {
    CHECK(py::parse_int("3857") == 3857LL);
    CHECK(py::parse_int(" 3857 ") == 3857LL);
    CHECK(py::parse_int("+12") == 12LL);
    CHECK(py::parse_int("-7") == -7LL);
    CHECK(py::parse_int("1_000") == 1000LL);
    CHECK_FALSE(py::parse_int("3.0").has_value());
    CHECK_FALSE(py::parse_int("").has_value());
    CHECK_FALSE(py::parse_int("x").has_value());
    CHECK_FALSE(py::parse_int("1__0").has_value());
    CHECK_FALSE(py::parse_int("_1").has_value());
    CHECK(py::parse_int("9223372036854775807") == 9223372036854775807LL);
    CHECK_FALSE(py::parse_int("99999999999999999999").has_value()); // not 64 bits
}

namespace {

/// The same double, the sign of a zero included.
bool same(double a, double b) {
    return a == b && std::signbit(a) == std::signbit(b);
}

} // namespace

TEST_CASE("py::round is Python's round(), also to tens and hundreds") {
    CHECK(same(py::round(1234.5, -2), 1200.0));
    CHECK(same(py::round(1250.0, -2), 1200.0));
    CHECK(same(py::round(1350.0, -2), 1400.0));
    CHECK(same(py::round(1250.0000001, -2), 1300.0));
    CHECK(same(py::round(-1250.0, -2), -1200.0));
    CHECK(same(py::round(-49.9, -2), -0.0));
    CHECK(same(py::round(49.9, -2), 0.0));
    CHECK(same(py::round(50.0, -2), 0.0));
    CHECK(same(py::round(150.0, -2), 200.0));
    CHECK(same(py::round(5000000000000001.0, -1), 5000000000000000.0));
    CHECK(same(py::round(123456789.0, -7), 120000000.0));
    CHECK(same(py::round(0.4, -1), 0.0));
    CHECK(same(py::round(9.9e+307, -308), 1e+308));
    CHECK(same(py::round(1e+308, -309), 0.0));
    CHECK(same(py::round(-1e+308, -320), -0.0));
    CHECK(same(py::round(2.5e+22, -22), 2e+22));
    CHECK(same(py::round(3.5e+22, -22), 4e+22));
    CHECK(same(py::round(1.5, -1), 0.0));
    CHECK(same(py::round(1e+300, -299), 1e+300));
    CHECK(same(py::round(12345.678, -3), 12000.0));
    CHECK(same(py::round(0.0, -3), 0.0));
    CHECK(same(py::round(-0.0, -3), -0.0));
    CHECK(same(py::round(6.5, 0), 6.0));
    CHECK(same(py::round(7.5, 0), 8.0));
    CHECK(same(py::round(5e-324, 329), 5e-324));
    CHECK(same(py::round(5e-324, 323), 0.0));
    CHECK(same(py::round(5e-324, 324), 5e-324));
    CHECK(same(py::round(0.5, 400), 0.5));
    CHECK(same(py::round(-5.5, -1), -10.0));
    CHECK(same(py::round(-15.0, -1), -20.0));
    CHECK(same(py::round(4.4e-05, 5), 4e-05));
    CHECK(same(py::round(1.23456789e-200, 205), 1.23457e-200));
    CHECK_THROWS_WITH_AS(py::round(1.7e+308, -308), "rounded value too large to represent",
                         std::overflow_error);
}

namespace {

/// The C locale de_DE.UTF-8 while it lives, if the system has it with its decimal comma
/// (the browser's C library takes the name but has a point only): printf and strtod write
/// and read "2,5" there.
class GermanLocale {
public:
    GermanLocale() : old_(std::setlocale(LC_ALL, nullptr)) {
        active_ = std::setlocale(LC_ALL, "de_DE.UTF-8") != nullptr &&
                  std::localeconv()->decimal_point[0] == ',';
    }
    ~GermanLocale() { std::setlocale(LC_ALL, old_.c_str()); }
    GermanLocale(const GermanLocale&) = delete;
    GermanLocale& operator=(const GermanLocale&) = delete;
    bool active() const { return active_; }

private:
    std::string old_;
    bool active_ = false;
};

} // namespace

TEST_CASE("py: numbers keep their point in a locale with a decimal comma") {
    // A program may take the user's locale: Qt does, on Linux and macOS
    const GermanLocale german;
    if (!german.active()) {
        MESSAGE("no locale de_DE.UTF-8 with a decimal comma here: not tested");
        return;
    }
    char printed[16];
    std::snprintf(printed, sizeof printed, "%.1f", 2.5);
    CHECK(std::string(printed) == "2,5"); // the locale is in effect
    CHECK(py::fixed(2.5, 1) == "2.5");
    CHECK(py::fixed(-1234.5678, 2) == "-1234.57");
    CHECK(py::general(0.5) == "0.5");
    CHECK(py::general(1234567.0) == "1.23457e+06");
    CHECK(py::general(6378137.5, 9) == "6378137.5");
    CHECK(py::general(-1e-300, 3) == "-1e-300");
    CHECK(same(py::round(2.675, 2), 2.67));
    CHECK(same(py::round(0.25, 1), 0.2));
    CHECK(same(py::round(-0.04, 1), -0.0));
    CHECK(same(py::round(1234.5678, 2), 1234.57));
    CHECK(py::parse_float("2.5") == 2.5);
    CHECK_FALSE(py::parse_float("2,5").has_value());
    CHECK(py::repr(2.5) == "2.5");
}
