"""Render the flat look's reference views with the snapshot tool, on WARP, and compare them
with the stored images in tests/reference/flat_look, pixel by pixel.

Usage (from the project folder, after building with the msvc preset):
    py -3.14 tools/check_flat_look.py [--snapshot build/msvc/qt/Release/mapglobe_snapshot.exe]
                                      [--out out/flat_look] [--views name,name] [--update]

The stored images were drawn by the first version of MapGlobe, and the flat look must stay
the same to the pixel. The snapshot tool draws on Direct3D 11 in software (WARP,
QSG_RHI_PREFER_SOFTWARE_RENDERER=1), so the images do not depend on the graphics card.
Each view prints the largest difference of a colour channel and how many pixels differ by
more than 2 and by more than 16 (of 255); a difference image is written for views that
differ. Only the bundled data is used. The exit status is 1 if any view differs.
--update stores the new images instead, for a change of the look made on purpose.
"""

import argparse
import os
import shutil
import subprocess
import sys

import numpy as np
from PySide6.QtGui import QImage

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REFERENCE = os.path.join(HERE, "tests", "reference", "flat_look")

VIEWS = [
    ("whole earth", ["--lon", "15", "--lat", "50", "--height", "18000000", "--coastlines",
                     "--graticule"]),
    ("northern europe", ["--lon", "16", "--lat", "64", "--height", "6000000", "--coastlines",
                         "--graticule"]),
    ("lofoten, low and tilted", ["--lon", "13.9", "--lat", "68.15", "--height", "25000",
                                 "--tilt", "78", "--coastlines"]),
    ("depth slices, a line below the camera",
     ["--lon", "15", "--lat", "68.5", "--height", "3000", "--heading", "30", "--tilt", "85",
      "--coastlines", "--line", "15,68.5,16.5,69.3@2990"]),
    ("depth slices by a depth clear",
     ["--lon", "15", "--lat", "68.5", "--height", "3000", "--heading", "30", "--tilt", "85",
      "--coastlines", "--line", "15,68.5,16.5,69.3@2990", "--depth-mode", "clear"]),
    ("the north pole", ["--lon", "0", "--lat", "90", "--height", "3000000", "--coastlines",
                        "--graticule"]),
    ("sky three times higher, at the horizon",
     ["--lon", "10", "--lat", "60", "--height", "200000", "--tilt", "80", "--sky-height", "3"]),
    ("tile edges", ["--lon", "-172", "--lat", "65.5", "--height", "1500000", "--edges"]),
    ("objects", ["--lon", "13.6", "--lat", "66.9", "--height", "30000", "--heading", "30",
                 "--tilt", "72", "--coastlines", "--objects"]),
]


def file_stem(name):
    return name.replace(" ", "_").replace(",", "")


def load(path):
    image = QImage(path).convertToFormat(QImage.Format.Format_RGBA8888)
    rows = np.frombuffer(bytes(image.constBits()), dtype=np.uint8)
    rows = rows.reshape(image.height(), image.bytesPerLine())[:, :image.width() * 4]
    return rows.reshape(image.height(), image.width(), 4).astype(np.int32)


def save_difference(path, difference):
    """The difference, 8 times brighter, as a grey image."""
    grey = np.clip(difference * 8, 0, 255).astype(np.uint8)
    height, width = grey.shape
    rgba = np.repeat(grey[:, :, None], 4, axis=2)
    rgba[:, :, 3] = 255
    QImage(rgba.tobytes(), width, height, width * 4, QImage.Format.Format_RGBA8888).save(path)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--snapshot", default=os.path.join(
        HERE, "build", "msvc", "qt", "Release", "mapglobe_snapshot.exe"))
    parser.add_argument("--out", default=os.path.join(HERE, "out", "flat_look"))
    parser.add_argument("--views", default="", help="names to run, comma separated (all)")
    parser.add_argument("--update", action="store_true",
                        help="store the new images as the references")
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    environment = dict(os.environ, QSG_RHI_PREFER_SOFTWARE_RENDERER="1")
    wanted = [v for v in args.views.split(",") if v]
    worst = 0
    for name, options in VIEWS:
        if wanted and name not in wanted:
            continue
        stem = file_stem(name)
        new_png = os.path.join(args.out, stem + ".png")
        reference_png = os.path.join(REFERENCE, stem + ".png")
        subprocess.run([args.snapshot, new_png, "--size", "1200x800"] + options, check=True,
                       env=environment, capture_output=True)
        if args.update:
            shutil.copyfile(new_png, reference_png)
            print("%-40s stored" % name)
            continue
        a = load(reference_png)
        b = load(new_png)
        if a.shape != b.shape:
            print("%-40s sizes differ: %s and %s" % (name, a.shape, b.shape))
            worst = 255
            continue
        difference = np.abs(a - b).max(axis=2)
        largest = int(difference.max())
        worst = max(worst, largest)
        print("%-40s largest difference %3d, pixels over 2: %6d, over 16: %6d (of %d)"
              % (name, largest, int((difference > 2).sum()), int((difference > 16).sum()),
                 difference.size))
        if largest > 0:
            save_difference(os.path.join(args.out, stem + "_difference.png"), difference)
    if not args.update:
        print("largest difference of all views: %d" % worst)
    return 1 if worst > 0 else 0


if __name__ == "__main__":
    sys.exit(main())
