// The Qt layer's tests. A QCoreApplication: they need an event loop (downloads, queued
// answers) and image decoding, but no platform plugin and no windows.

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <QCoreApplication>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    doctest::Context context(argc, argv);
    return context.run();
}
