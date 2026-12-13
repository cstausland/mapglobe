"""Installs Qt for MSVC on Windows from Qt's download server, for the wheels' builds
(install_qt.sh): only the parts MapGlobe needs, Qt Base and Qt Shader Tools.

Qt's server lists Qt 6.12 for Windows in one folder per toolchain
(qt6_6121/qt6_6121_msvc2022_64), which aqtinstall 3.3.0 does not read yet; Linux and macOS
keep the old layout. The archives there hold paths relative to the Qt folder (bin/,
lib/, ...), so they are unpacked into it. Each archive is checked against the SHA-1 the
server gives for it.

    python install_qt_windows.py 6.12.1 C:/Qt/6.12.1/msvc2022_64
"""

import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import xml.etree.ElementTree as ET

SERVER = "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop"
# package (with {v}, the version without dots) -> its archives that are needed, by the
# archive name's first word
PARTS = {
    "qt.qt6.{v}.win64_msvc2022_64": ["qtbase"],
    "qt.qt6.{v}.addons.qtshadertools.win64_msvc2022_64": ["qtshadertools"],
}


def fetch(url):
    with urllib.request.urlopen(url, timeout=300) as answer:
        return answer.read()


def unpack(archive, folder):
    seven = shutil.which("7z")
    if seven is None and os.path.exists(r"C:\Program Files\7-Zip\7z.exe"):
        seven = r"C:\Program Files\7-Zip\7z.exe"
    if seven is not None:
        subprocess.run([seven, "x", "-y", "-bd", "-o" + folder, archive], check=True,
                       stdout=subprocess.DEVNULL)
    else:  # Windows' own tar reads 7z archives too
        tar = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "tar.exe")
        subprocess.run([tar, "-xf", archive, "-C", folder], check=True)


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: install_qt_windows.py <version, such as 6.12.1> <Qt folder>")
    version, folder = sys.argv[1], sys.argv[2]
    v = version.replace(".", "")
    base = f"{SERVER}/qt6_{v}/qt6_{v}_msvc2022_64"
    packages = {p.findtext("Name"): p
                for p in ET.fromstring(fetch(base + "/Updates.xml")).findall("PackageUpdate")}
    os.makedirs(folder, exist_ok=True)
    with tempfile.TemporaryDirectory() as scratch:
        for pattern, wanted in PARTS.items():
            name = pattern.format(v=v)
            if name not in packages:
                sys.exit(f"{name} is not in {base}/Updates.xml")
            package = packages[name]
            archives = [a.strip() for a in package.findtext("DownloadableArchives").split(",")]
            chosen = [a for a in archives if a.split("-")[0] in wanted]
            if len(chosen) != len(wanted):
                sys.exit(f"{name}: no archive for each of {wanted} in {archives}")
            for archive in chosen:
                url = f"{base}/{name}/{package.findtext('Version')}{archive}"
                data = fetch(url)
                expected = fetch(url + ".sha1").decode("ascii").split()[0].lower()
                if hashlib.sha1(data).hexdigest() != expected:
                    sys.exit(f"{archive}: the SHA-1 does not match the server's")
                path = os.path.join(scratch, archive)
                with open(path, "wb") as f:
                    f.write(data)
                unpack(path, folder)
                print(f"{archive}: {len(data) / 1e6:.1f} MB, unpacked into {folder}")


if __name__ == "__main__":
    main()
