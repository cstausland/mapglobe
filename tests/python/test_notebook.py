"""The notebooks of examples/: every cell runs, and the files have their pictures. A browser draws
them, and maps and heights come from the web; without the web the pictures lack them.

Run: py -3.14 -m unittest discover -s tests/python (as test_package.py)"""

import base64
import copy
import json
import os
import struct
import sys
import unittest
import warnings

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(HERE, "tools"))
import run_notebook  # noqa: E402

NOTEBOOKS = {"globe.ipynb": 6, "colab.ipynb": 2}  # and how many pictures they have


def read(name):
    with open(os.path.join(HERE, "examples", name), encoding="utf-8") as file:
        return json.load(file)


def pictures(notebook):
    """The size of each cell's picture, by the cell's number."""
    out = {}
    for number, cell in enumerate(notebook["cells"]):
        for output in cell.get("outputs", []):
            data = output.get("data", {}).get("image/png")
            if data:
                png = base64.b64decode(data)
                assert png.startswith(b"\x89PNG")
                out[number] = struct.unpack(">II", png[16:24])
    return out


class Notebook(unittest.TestCase):
    def test_the_file_has_its_results(self):
        for name, count in NOTEBOOKS.items():
            with self.subTest(name):
                self.check_results(read(name), count)

    def check_results(self, notebook, count):
        self.assertEqual(len(pictures(notebook)), count)
        code = [cell for cell in notebook["cells"] if cell["cell_type"] == "code"]
        self.assertEqual([cell["execution_count"] for cell in code],
                         list(range(1, len(code) + 1)))
        text = json.dumps(notebook)
        for word in ("127.0.0.1", "localhost", "\\Users\\", "/home/", "Traceback"):
            self.assertNotIn(word, text)  # nothing of the computer it ran on

    def test_it_runs(self):
        run_notebook.find_mapglobe()
        from mapglobe._globe import _page_folder
        from mapglobe._window import app_browser
        try:
            _page_folder()
        except RuntimeError as e:
            self.skipTest(str(e))
        if app_browser(shown=False) is None:
            self.skipTest("no browser that draws pictures")
        for name in NOTEBOOKS:
            with self.subTest(name):
                self.check_run(read(name))

    def check_run(self, saved):
        notebook = copy.deepcopy(saved)
        for cell in notebook["cells"]:
            if cell["cell_type"] == "code":
                cell["outputs"] = []
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", UserWarning)  # tiles that did not come in time
            run_notebook.run(notebook)
        self.assertEqual(pictures(notebook), pictures(saved))
        self.assertEqual("Saved, True" in json.dumps(notebook), "Saved, True" in json.dumps(saved))


if __name__ == "__main__":
    unittest.main()
