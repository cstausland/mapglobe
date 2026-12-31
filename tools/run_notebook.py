"""Runs a notebook of examples/ without Jupyter, and writes its results into it, so that a
page that only shows the file, as GitHub's does, has the pictures.

    python tools/run_notebook.py examples/globe.ipynb

Each code cell runs in turn, and the value of its last line is its result, as in Jupyter; a cell
that installs something (%pip) does not, since MapGlobe is there. In
place of a live globe (Globe.show()), which a file cannot hold, there is a picture of it.
MapGlobe is taken from where the tests take it (docs/building.md); the pictures need Chrome,
Edge, Brave or Chromium."""

import ast
import base64
import contextlib
import io
import json
import os
import sys
import types

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_mapglobe():
    """The development build, when there is one; else the installed package."""
    sys.path.insert(0, os.environ.get("MAPGLOBE_PYTHON_PATH",
                                      os.path.join(ROOT, "build", "msvc", "python")))
    page = os.path.join(ROOT, "build", "web", "web", "page")
    import mapglobe
    package = os.path.dirname(os.path.abspath(mapglobe.__file__))
    if not os.path.isdir(os.path.join(package, "page")) and os.path.isdir(page):
        os.environ.setdefault("MAPGLOBE_WEB_DIR", page)
    return mapglobe


def data_of(value):
    """What a notebook file keeps of a value: its data by type."""
    out = {"text/plain": repr(value).splitlines(True)}
    if hasattr(value, "_repr_png_"):
        out["image/png"] = base64.b64encode(value._repr_png_()).decode("ascii") + "\n"
    return out


def run(notebook):
    """Runs the cells and puts their results in the notebook (its JSON, as a dict)."""
    mapglobe = find_mapglobe()
    names = {"__name__": "__main__"}
    outputs = []

    def display(data, raw):
        globes = [v for v in names.values() if isinstance(v, mapglobe.Globe)]
        picture = data_of(globes[-1].picture(800, 450))
        outputs.append({"output_type": "display_data", "metadata": {}, "data": picture})
    ipython = types.ModuleType("IPython")
    ipython.get_ipython = lambda: types.SimpleNamespace(kernel=object())
    ipython.display = types.ModuleType("IPython.display")
    ipython.display.display = display
    before = {name: sys.modules.get(name) for name in ("IPython", "IPython.display")}
    sys.modules.update({"IPython": ipython, "IPython.display": ipython.display})
    try:
        count = 0
        for cell in notebook["cells"]:
            if cell["cell_type"] != "code":
                continue
            count += 1
            outputs = []
            if "".join(cell["source"]).startswith("%pip"):
                cell["execution_count"] = count
                continue
            tree = ast.parse("".join(cell["source"]))
            last = None
            if tree.body and isinstance(tree.body[-1], ast.Expr):
                last = ast.Expression(tree.body.pop().value)
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                exec(compile(tree, "cell %d" % count, "exec"), names)
                value = eval(compile(last, "cell %d" % count, "eval"), names) if last else None
            if said.getvalue():
                outputs.insert(0, {"output_type": "stream", "name": "stdout",
                                   "text": said.getvalue().splitlines(True)})
            if value is not None:
                outputs.append({"output_type": "execute_result", "execution_count": count,
                                "metadata": {}, "data": data_of(value)})
            cell["execution_count"] = count
            cell["outputs"] = outputs
    finally:
        for name, module in before.items():
            if module is None:
                del sys.modules[name]
            else:
                sys.modules[name] = module
        for value in names.values():
            if isinstance(value, mapglobe.Globe):
                value.close()


def main():
    path = os.path.abspath(sys.argv[1])
    with open(path, encoding="utf-8") as file:
        notebook = json.load(file)
    run(notebook)
    with open(path, "w", encoding="utf-8", newline="\n") as file:
        json.dump(notebook, file, ensure_ascii=False, indent=1)
        file.write("\n")


if __name__ == "__main__":
    main()
