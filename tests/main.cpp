// The tests' main. With MAPGLOBE_TEST_LOCALE set (de_DE.UTF-8, say), every test runs in that
// C locale, as in a program that takes the user's locale (Qt does, on Linux and macOS): a
// decimal comma there must not reach the numbers MapGlobe writes and reads. Exit code 77
// when the system has no such locale.

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <clocale>
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    const char* locale = std::getenv("MAPGLOBE_TEST_LOCALE");
    if (locale && *locale) {
        if (!std::setlocale(LC_ALL, locale)) {
            std::fprintf(stderr, "MAPGLOBE_TEST_LOCALE: no locale %s here\n", locale);
            return 77;
        }
        std::printf("In the locale %s (decimal point '%s')\n", locale,
                    std::localeconv()->decimal_point);
    }
    doctest::Context context(argc, argv);
    return context.run();
}
