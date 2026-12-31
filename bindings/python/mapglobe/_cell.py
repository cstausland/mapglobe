"""A globe in a notebook's cell as a widget (anywidget), whose page needs no address: it comes
over the notebook's own channel (_channel.py).

What such a page says waits while a cell runs. A cell that itself waits for the page
(Globe.settle, Globe.picture) takes the globes' messages from those that wait, with hear()."""

import functools
import sys
import threading
import weakref

import anywidget
import traitlets

from mapglobe._channel import Channel

_channels = weakref.WeakValueDictionary()  # a widget's id -> its Channel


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
    _channels[widget.model_id] = channel
    globe._channels.append(channel)
    return widget


def _waiting():
    """(the kernel, the stream whose messages wait while this cell runs), or None: not in a
    cell, or a kernel that is made otherwise than ipykernel 6 and 7."""
    ipython = sys.modules.get("IPython")
    shell = ipython.get_ipython() if ipython is not None else None
    kernel = getattr(shell, "kernel", None)
    if kernel is None or threading.current_thread() is not threading.main_thread():
        return None
    stream = getattr(kernel, "shell_stream", None)
    if getattr(kernel, "shell_channel_thread", None) is not None:  # it reads that one
        try:
            pair = kernel.shell_channel_thread.manager.get_shell_channel_to_subshell_pair(None)
            stream = pair.to_stream
        except AttributeError:
            return None
    if (getattr(stream, "_recv_callback", None) is None or not hasattr(stream, "_run_callback")
            or getattr(kernel, "session", None) is None):
        return None
    return kernel, stream


def _said(session, message):
    """(channel, what is said, buffers) when the message is to a globe's widget, or None."""
    try:
        _, parts = session.feed_identities(message, copy=False)
        # Only looked at: a message may be unpacked once
        if session.unpack(parts[1].bytes)["msg_type"] != "comm_msg":
            return None
        content = session.unpack(parts[4].bytes)
        channel = _channels.get(content["comm_id"])
        if channel is None or content["data"].get("method") != "custom":
            return None
        whole = session.deserialize(parts, content=True, copy=False)
        return channel, whole["content"]["data"]["content"], whole["buffers"]
    except (ValueError, KeyError, IndexError, TypeError, AttributeError):
        return None


def hear(seconds):
    """In a cell that runs: take what the globes' pages have said, and wait so long for it when
    there is nothing. All other messages go where they would have gone, in their order, and
    wait for the cell's end. False when that cannot be done here."""
    found = _waiting()
    if found is None:
        return False
    import zmq
    kernel, stream = found
    if stream.socket.poll(int(seconds * 1000), zmq.POLLIN):
        while True:
            try:
                message = stream.socket.recv_multipart(zmq.NOBLOCK, copy=False)
            except zmq.Again:
                break
            said = _said(kernel.session, message)
            if said is None:
                stream._run_callback(stream._recv_callback, message)
            else:
                said[0].hear(*said[1:])
    return True
