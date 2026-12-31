// The page's side of mapglobe::web: a JavaScript library for Emscripten's linker
// (--js-library). The functions named mapglobe_js_* are called from C++
// (src/web/globe_web_js.hpp); they answer through the mapglobe_web_* functions there.

var LibraryMapGlobe = {
  $MapGlobe__deps: ["malloc", "free", "mapglobe_web_image", "mapglobe_web_bytes",
                    "mapglobe_web_failed", "$stringToNewUTF8"],
  $MapGlobe: {
    TIMEOUT_MS: 20000,
    running: new Map(), // host -> its AbortControllers, by ticket
    views: new Map(),   // view -> its canvas and what is listening on it
    canvas: null,

    // A 2D canvas of this size, cleared, whose pixels are read back
    context(width, height) {
      const canvas = MapGlobe.canvas ??= document.createElement("canvas");
      canvas.width = width; // this clears it and resets its state
      canvas.height = height;
      return canvas.getContext("2d", {willReadFrequently: true});
    },

    // Bytes into the program's memory, for the time of the call
    lend(bytes, use) {
      const at = _malloc(Math.max(bytes.length, 1));
      HEAPU8.set(bytes, at);
      try {
        use(at);
      } finally {
        _free(at);
      }
    },

    fail(host, ticket, status, retryAfter, error) {
      const text = stringToNewUTF8(String(error));
      _mapglobe_web_failed(host, ticket, status, retryAfter, text);
      _free(text);
    },

    // An image file decoded and its pixels handed over; its longer side maxSize pixels
    // when that is above 0
    async decode(host, ticket, blob, maxSize, wanted) {
      const image = await createImageBitmap(blob, {colorSpaceConversion: "none"});
      if (!wanted()) {
        image.close();
        return;
      }
      const scale = maxSize > 0 ? maxSize / Math.max(image.width, image.height, 1) : 1;
      const width = Math.max(Math.round(image.width * scale), 1);
      const height = Math.max(Math.round(image.height * scale), 1);
      const context = MapGlobe.context(width, height);
      context.imageSmoothingQuality = "high";
      context.drawImage(image, 0, 0, width, height);
      image.close();
      MapGlobe.lend(context.getImageData(0, 0, width, height).data,
                    (at) => _mapglobe_web_image(host, ticket, width, height, at));
    },

    // Run a request that can be stopped, and say when it failed
    async run(host, ticket, work) {
      const stop = new AbortController();
      const mine = MapGlobe.running.get(host) ?? new Map();
      MapGlobe.running.set(host, mine);
      mine.set(ticket, stop);
      const wanted = () => mine.get(ticket) === stop;
      const late = setTimeout(() => stop.abort(new Error("no answer in time")),
                              MapGlobe.TIMEOUT_MS);
      let failure = null;
      try {
        failure = await work(stop.signal, wanted);
      } catch (error) {
        failure = {status: 0, retryAfter: 0, error: error?.message ?? error};
      }
      clearTimeout(late);
      if (wanted()) {
        mine.delete(ticket);
        if (failure) {
          MapGlobe.fail(host, ticket, failure.status, failure.retryAfter, failure.error);
        }
      }
    },
  },

  mapglobe_js_fetch__deps: ["$MapGlobe", "$UTF8ToString"],
  mapglobe_js_fetch: (host, ticket, url, asImage, maxSize) => {
    const address = UTF8ToString(url);
    MapGlobe.run(host, ticket, async (signal, wanted) => {
      const answer = await fetch(address, {signal});
      if (!answer.ok) {
        // Retry-After in seconds; another site's is seen only when it says so
        const wait = Number(answer.headers.get("Retry-After"));
        return {status: answer.status, retryAfter: wait > 0 ? wait : 0,
                error: `HTTP ${answer.status}`};
      }
      if (asImage) {
        await MapGlobe.decode(host, ticket, await answer.blob(), maxSize, wanted);
      } else {
        const bytes = new Uint8Array(await answer.arrayBuffer());
        if (wanted()) {
          MapGlobe.lend(bytes, (at) => _mapglobe_web_bytes(host, ticket, at, bytes.length));
        }
      }
      return null;
    });
  },

  mapglobe_js_decode__deps: ["$MapGlobe"],
  mapglobe_js_decode: (host, ticket, at, size, maxSize) => {
    const blob = new Blob([HEAPU8.slice(at, at + size)]);
    MapGlobe.run(host, ticket, async (signal, wanted) => {
      await MapGlobe.decode(host, ticket, blob, maxSize, wanted);
      return null;
    });
  },

  mapglobe_js_abort__deps: ["$MapGlobe"],
  mapglobe_js_abort: (host, ticket) => {
    const mine = MapGlobe.running.get(host);
    const stop = mine?.get(ticket);
    mine?.delete(ticket);
    stop?.abort();
  },

  // A text on a box; its pixels, which the caller frees, and its size at `size`
  mapglobe_js_label__deps: ["$MapGlobe", "$UTF8ToString", "malloc"],
  mapglobe_js_label: (text, pixels, family, colour, background, padding, size) => {
    const lines = UTF8ToString(text).split("\n");
    const font = `${Math.max(1, Math.round(pixels))}px ${UTF8ToString(family)}`;
    let context = MapGlobe.context(1, 1);
    context.font = font;
    let across = 0;
    for (const line of lines) {
      across = Math.max(across, context.measureText(line).width);
    }
    const metrics = context.measureText("Mg");
    const ascent = metrics.fontBoundingBoxAscent;
    const line_height = ascent + metrics.fontBoundingBoxDescent;
    const width = Math.max(1, Math.ceil(across + 2 * padding));
    const height = Math.max(1, Math.ceil(line_height * lines.length + 2 * padding));
    context = MapGlobe.context(width, height);
    context.font = font;
    context.fillStyle = UTF8ToString(background);
    context.fillRect(0, 0, width, height);
    context.fillStyle = UTF8ToString(colour);
    lines.forEach((line, k) => {
      context.fillText(line, padding, padding + ascent + k * line_height);
    });
    const data = context.getImageData(0, 0, width, height).data;
    const at = _malloc(data.length);
    HEAPU8.set(data, at);
    HEAP32[size >> 2] = width;
    HEAP32[(size >> 2) + 1] = height;
    return at;
  },

  // A symbol on a square of `side` pixels, its middle at the square's: a polygon's corners
  // (x, y), or a circle; its pixels, which the caller frees
  mapglobe_js_symbol__deps: ["$MapGlobe", "$UTF8ToString", "malloc"],
  mapglobe_js_symbol: (side, points, count, radius, fill, outline, outlineWidth) => {
    const context = MapGlobe.context(side, side);
    context.translate(side / 2, side / 2);
    context.beginPath();
    if (count === 0) {
      context.arc(0, 0, radius, 0, 2 * Math.PI);
    } else {
      for (let k = 0; k < count; ++k) {
        context.lineTo(HEAPF64[(points >> 3) + 2 * k], HEAPF64[(points >> 3) + 2 * k + 1]);
      }
      context.closePath();
    }
    context.fillStyle = UTF8ToString(fill);
    context.fill();
    if (outlineWidth > 0) {
      context.strokeStyle = UTF8ToString(outline);
      context.lineWidth = outlineWidth;
      context.stroke();
    }
    const data = context.getImageData(0, 0, side, side).data;
    const at = _malloc(data.length);
    HEAPU8.set(data, at);
    return at;
  },

  // Listen on a canvas; 0 when the page has none by that selector
  mapglobe_js_attach__deps: ["$MapGlobe", "$UTF8ToString", "$stringToNewUTF8", "free",
                             "mapglobe_web_mouse", "mapglobe_web_wheel", "mapglobe_web_key",
                             "mapglobe_web_resized", "mapglobe_web_touch",
                             "mapglobe_web_shown", "mapglobe_web_context"],
  mapglobe_js_attach: (view, selector) => {
    const canvas = document.querySelector(UTF8ToString(selector));
    if (!(canvas instanceof HTMLCanvasElement)) {
      return 0;
    }
    const PRESS = 0, MOVE = 1, RELEASE = 2, DOUBLE = 3, LEAVE = 4;
    const stop = new AbortController(); // ends every listener
    const listen = (target, name, call, options) =>
      target.addEventListener(name, call, {...options, signal: stop.signal});
    const modifiers = (e) => (e.shiftKey ? 1 : 0) | (e.ctrlKey ? 2 : 0) | (e.altKey ? 4 : 0);
    const padding = () => {
      const style = getComputedStyle(canvas);
      return [style.paddingLeft, style.paddingTop, style.paddingRight, style.paddingBottom]
        .map((size) => parseFloat(size) || 0);
    };
    // Where a mouse or a finger is on the globe's picture, which is inside the canvas's
    // border and padding, and which the page's style may have scaled (transform)
    const place = () => {
      const box = canvas.getBoundingClientRect();
      const [left, top] = padding();
      const across = box.width / canvas.offsetWidth || 1;
      const down = box.height / canvas.offsetHeight || 1;
      return (e) => [(e.clientX - box.left) / across - canvas.clientLeft - left,
                     (e.clientY - box.top) / down - canvas.clientTop - top];
    };
    const mouse = (kind, e) => {
      const [x, y] = place()(e);
      _mapglobe_web_mouse(view, kind, x, y, e.button ?? -1, modifiers(e));
    };
    let pressed = 0; // buttons down since a press on the canvas
    listen(canvas, "mousedown", (e) => {
      e.preventDefault(); // no text selected, no picture dragged
      canvas.focus({preventScroll: true});
      pressed |= 1 << e.button;
      // Every second press of a row is a double click's
      mouse(e.detail > 0 && e.detail % 2 === 0 ? DOUBLE : PRESS, e);
    });
    // On the window, so that a drag goes on outside the canvas
    listen(window, "mousemove", (e) => {
      if (pressed || e.target === canvas) {
        mouse(MOVE, e);
      }
    });
    listen(window, "mouseup", (e) => {
      if (pressed & (1 << e.button)) {
        pressed &= ~(1 << e.button);
        mouse(RELEASE, e);
      }
    });
    listen(canvas, "mouseleave", (e) => {
      if (!pressed) {
        mouse(LEAVE, e);
      }
    });
    listen(canvas, "contextmenu", (e) => e.preventDefault()); // the right button zooms
    listen(canvas, "wheel", (e) => {
      e.preventDefault();
      const turned = e.deltaY || e.deltaX;
      // A notch is 120, away from the user above 0; it is about 100 pixels, or 3 lines
      const unit = e.deltaMode === 0 ? 1.2 : e.deltaMode === 1 ? 40 : 120;
      const [x, y] = place()(e);
      _mapglobe_web_wheel(view, x, y, -turned * unit, modifiers(e));
    }, {passive: false});
    // The fingers: every one on the canvas, each time one changes
    const it = {canvas, onePage: false};
    let touching = false; // the globe has been told of a finger
    const tell = (list, takenAway, when) => {
      const at = place();
      const fingers = Float64Array.from([...list].flatMap((t) => [t.identifier, ...at(t)]));
      touching = list.length > 0;
      MapGlobe.lend(new Uint8Array(fingers.buffer),
                    (at) => _mapglobe_web_touch(view, at, list.length, takenAway ? 1 : 0, when));
    };
    const touch = (e) => {
      if (it.onePage && e.targetTouches.length < 2) {
        // The page's; it makes a tap a mouse's click
        if (touching) {
          tell([], false, e.timeStamp);
          e.preventDefault();
        }
        return;
      }
      if (e.cancelable) {
        e.preventDefault(); // no scrolling, no zooming, no mouse events after it
      }
      if (e.type === "touchstart") {
        canvas.focus({preventScroll: true});
      }
      tell(e.targetTouches, false, e.timeStamp);
    };
    for (const name of ["touchstart", "touchmove", "touchend"]) {
      listen(canvas, name, touch, {passive: false});
    }
    listen(canvas, "touchcancel", (e) => {
      if (touching) {
        tell([], true, e.timeStamp);
      }
    });
    canvas.style.touchAction = "none";
    const NAMES = {ArrowLeft: "Left", ArrowRight: "Right", ArrowUp: "Up", ArrowDown: "Down",
                   "+": "Plus", "=": "Plus", "-": "Minus", PageUp: "PageUp",
                   PageDown: "PageDown", Escape: "Escape", n: "N", u: "U", r: "R", l: "L",
                   t: "T"};
    listen(canvas, "keydown", (e) => {
      const name = NAMES[e.key.length === 1 ? e.key.toLowerCase() : e.key];
      // With Ctrl (or Cmd) only the arrows are the globe's: the rest are the browser's
      if (!name || e.metaKey || (e.ctrlKey && !e.key.startsWith("Arrow"))) {
        return;
      }
      const text = stringToNewUTF8(name);
      if (_mapglobe_web_key(view, text, modifiers(e))) {
        e.preventDefault();
      }
      _free(text);
    });
    if (!canvas.hasAttribute("tabindex")) {
      canvas.tabIndex = 0; // it can have the focus, and so the keys
    }
    const measure = (entry) => {
      const [left, top, right, bottom] = padding();
      const width = Math.max(canvas.clientWidth - left - right, 0);
      const height = Math.max(canvas.clientHeight - top - bottom, 0);
      const exact = entry?.devicePixelContentBoxSize?.[0]; // whole pixels of the screen
      // Not the simulated screen's in a browser's developer tools: then the ratio's
      const pixels = (size, told) =>
        Math.abs(told - size * devicePixelRatio) <= 1 ? told : Math.round(size * devicePixelRatio);
      _mapglobe_web_resized(view, width, height, pixels(width, exact?.inlineSize),
                            pixels(height, exact?.blockSize));
    };
    const observer = new ResizeObserver((entries) => measure(entries[entries.length - 1]));
    try {
      observer.observe(canvas, {box: "device-pixel-content-box"});
    } catch {
      observer.observe(canvas); // a browser that does not tell them
    }
    // The page moved to a denser screen, or was zoomed: the canvas may keep its CSS size
    const watch_ratio = () => {
      listen(matchMedia(`(resolution: ${devicePixelRatio}dppx)`), "change", () => {
        measure();
        watch_ratio();
      }, {once: true});
    };
    watch_ratio();
    // Scrolled out of the window, or taken off the page: no frames. A little before it is
    // seen it is drawn again.
    const sight = new IntersectionObserver((entries) => {
      _mapglobe_web_shown(view, entries[entries.length - 1].isIntersecting ? 1 : 0);
    }, {rootMargin: "100px"});
    sight.observe(canvas);
    // The browser may take the graphics away (a telephone's, in the background) and give
    // them back, empty
    listen(canvas, "webglcontextlost", (e) => {
      e.preventDefault(); // or they never come back
      _mapglobe_web_context(view, 0);
    });
    listen(canvas, "webglcontextrestored", () => {
      const gl = canvas.getContext("webgl2");
      for (const name of gl.getSupportedExtensions() ?? []) {
        if (!/lose_context|debug/.test(name)) {
          gl.getExtension(name); // as Emscripten does with a new context
        }
      }
      _mapglobe_web_context(view, 1);
    });
    MapGlobe.views.set(view, Object.assign(it, {stop, observer, sight}));
    measure();
    return 1;
  },

  // Asked for once more, as the browser says why in an event of that moment
  mapglobe_js_refusal__deps: ["$UTF8ToString", "$stringToNewUTF8"],
  mapglobe_js_refusal: (selector) => {
    const canvas = document.querySelector(UTF8ToString(selector));
    let why = canvas ? "" : "there is no such canvas";
    const hear = (e) => { why = e.statusMessage ?? ""; };
    canvas?.addEventListener("webglcontextcreationerror", hear);
    canvas?.getContext("webgl2");
    canvas?.removeEventListener("webglcontextcreationerror", hear);
    return stringToNewUTF8(why);
  },

  mapglobe_js_one_finger__deps: ["$MapGlobe"],
  mapglobe_js_one_finger: (view, forPage) => {
    const it = MapGlobe.views.get(view);
    if (it) {
      it.onePage = !!forPage;
      it.canvas.style.touchAction = forPage ? "pan-x pan-y" : "none";
    }
  },

  mapglobe_js_detach__deps: ["$MapGlobe"],
  mapglobe_js_detach: (view) => {
    const it = MapGlobe.views.get(view);
    it?.stop.abort();
    it?.observer.disconnect();
    it?.sight.disconnect();
    MapGlobe.views.delete(view);
  },

  mapglobe_js_cursor__deps: ["$MapGlobe", "$UTF8ToString"],
  mapglobe_js_cursor: (view, name) => {
    const it = MapGlobe.views.get(view);
    if (it) {
      it.canvas.style.cursor = UTF8ToString(name);
    }
  },

  mapglobe_js_pixels__deps: ["$MapGlobe"],
  mapglobe_js_pixels: (view, width, height) => {
    const it = MapGlobe.views.get(view);
    if (it) {
      it.canvas.width = width;
      it.canvas.height = height;
    }
  },
};

mergeInto(LibraryManager.library, LibraryMapGlobe);
