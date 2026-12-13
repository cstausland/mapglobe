#!/usr/bin/env bash
# Installs Qt 6.12 (Qt Base and Qt Shader Tools) for the wheels' builds (pyproject.toml,
# [tool.cibuildwheel], before-all), from Qt's download server with aqtinstall. On Linux it
# runs in the manylinux container and also installs the system libraries Qt's CMake files
# look for, and that PySide6's QtGui needs when the wheel is tested.
#
#   bash tools/ci/install_qt.sh windows|linux|macos
set -euo pipefail

QT_VERSION=6.12.1

case "${1:-}" in
    windows)
        host=windows; arch=win64_msvc2022_64; out=C:/Qt; python=python ;;
    linux)
        host=linux; arch=linux_gcc_64; out=/opt/Qt; python=/opt/python/cp312-cp312/bin/python
        dnf install -y mesa-libGL-devel mesa-libEGL-devel libglvnd-devel libxkbcommon-devel \
            fontconfig-devel freetype-devel vulkan-headers glib2 dbus-libs ;;
    macos)
        host=mac; arch=clang_64; out="$HOME/Qt"; python=python3 ;;
    *)
        echo "usage: install_qt.sh windows|linux|macos" >&2
        exit 2 ;;
esac

"$python" -m pip install --quiet "aqtinstall>=3.3"
"$python" -m aqt install-qt "$host" desktop "$QT_VERSION" "$arch" -m qtshadertools -O "$out"
