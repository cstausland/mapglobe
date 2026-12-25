"""A globe in a notebook's cell as a widget (anywidget), whose page needs no address: it comes
over the notebook's own channel (_channel.py)."""

import functools
import os

import anywidget
import traitlets

from mapglobe._channel import Channel


@functools.lru_cache(maxsize=None)
def _widget_class(path):
    """The widget with the script in this file."""
    with open(path, encoding="utf-8") as file:
        script = file.read()

    class GlobeCell(anywidget.AnyWidget):
        _esm = script
        width = traitlets.Int(0).tag(sync=True)  # CSS pixels; 0: the cell's
        height = traitlets.Int(500).tag(sync=True)

    return GlobeCell


def cell_of(globe, width, height):
    """A widget that shows the globe."""
    files = globe._files()
    globe._begin()
    widget = _widget_class(files["notebook_cell.js"])(width=width or 0, height=height)
    channel = Channel(globe, files, widget.send)
    widget.on_msg(lambda _, said, buffers: channel.hear(said))
    return widget
