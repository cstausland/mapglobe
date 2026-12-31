"""A globe in a notebook's cell as a widget (anywidget), whose page needs no address: it comes
over the notebook's own channel (_channel.py)."""

import functools

import anywidget
import traitlets

from mapglobe import _kernel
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

        def __repr__(self):
            # What a notebook shows that was open before anywidget was installed
            return "Reload this page (F5) and run the cell again to see the globe."

    return GlobeCell


def cell_of(globe, width, height):
    """A widget that shows the globe."""
    files = globe._files()
    globe._begin()
    widget = _widget_class(files["notebook_cell.js"])(width=width or 0, height=height)
    channel = Channel(globe, files, widget.send)
    widget.on_msg(lambda _, said, buffers: channel.hear(said, buffers))
    _kernel.channels[widget.model_id] = channel
    globe._channels.append(channel)
    return widget
