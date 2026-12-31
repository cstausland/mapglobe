// The globe's page in a notebook's cell when Python runs on another computer: a widget
// (anywidget). The page is the usual one, in a frame; what it fetches from the globe's server
// goes over the notebook's own channel instead, to mapglobe/_channel.py, which says why the
// messages have numbers.

const BASE = "https://globe.invalid/"; // nothing is there: channel_fetch takes these addresses
const PART = 256 * 1024; // the most bytes in one message
const REPEAT_MS = [1500, 3000, 6000, 12000, 24000, 48000]; // a request without an answer is made again

/// The channel of one page. again(): begin again, as another page. draw(id): Python wants a
/// picture; it may say so more than once.
function open_channel(model, again, draw) {
  const view = Array.from(crypto.getRandomValues(new Uint32Array(4)), (n) => n.toString(36)).join("-");
  const answers = new Map(); // id -> an answer that is awaited, or on its way
  let last_id = 0, closed = false;
  // Of the numbered messages: all up to `whole` have come, and those of `beyond`
  let whole = 0, last = 0;
  const beyond = new Set();
  // What has come is said now and then. While a cell runs nobody hears it, and it would only
  // pile up: until Python confirms the last time, the pauses grow
  let said = 0, confirmed = 0, said_at = -Infinity, wait = 300, timer = null, due = Infinity;

  const send = (message, buffers) => { model.send({view, ...message}, undefined, buffers); };
  const say_got = () => {
    timer = null;
    due = Infinity;
    if (closed) {
      return;
    }
    const missing = [];
    for (let n = whole + 1; n <= last && missing.length < 1000; ++n) {
      if (!beyond.has(n)) {
        missing.push(n);
      }
    }
    const upto = missing.length === 1000 ? missing.at(-1) : last;
    wait = confirmed === said ? 300 : Math.min(wait * 2, 60000);
    said_at = performance.now();
    send({method: "GOT", last: upto, missing, count: ++said});
    if (missing.length > 0) {
      plan(wait); // until they have come
    }
  };
  const plan = (ms) => {
    const at = performance.now() + ms;
    if (at < due) {
      clearTimeout(timer);
      due = at;
      timer = setTimeout(say_got, ms);
    }
  };

  /// The answer's messages in their order
  const deliver = (id, one) => {
    for (let part; (part = one.parts.get(one.next)); ++one.next) {
      one.parts.delete(one.next);
      const [message, bytes] = part;
      if (message.kind === "head") {
        clearTimeout(one.repeat);
        const empty = message.status === 204;
        const body = empty ? null : new ReadableStream({start(to) { one.to = to; }});
        one.done(new Response(message.packed ? body.pipeThrough(new DecompressionStream("gzip")) : body,
                              {status: message.status, headers: message.headers}));
      } else if (message.kind === "part") {
        one.to?.enqueue(bytes);
      } else {
        one.to?.close();
        answers.delete(id);
      }
    }
  };
  const hear = (message, buffers) => {
    if (message?.view !== view || closed) {
      return;
    }
    if (message.again) {
      again();
      return;
    }
    if (message.picture) {
      draw(message.picture);
      return;
    }
    if (message.note) {
      last = Math.max(last, message.note);
      plan(0);
      return;
    }
    const {n, id, k} = message;
    confirmed = Math.max(confirmed, message.got);
    const known = n <= whole || beyond.has(n);
    if (!known) {
      const gap = n > last + 1;
      last = Math.max(last, n);
      beyond.add(n);
      while (beyond.delete(whole + 1)) {
        ++whole;
      }
      const one = answers.get(id);
      if (one) {
        const b = buffers?.[0];
        // A copy: the notebook may use its buffer again
        const bytes = b && new Uint8Array(b.buffer ?? b, b.byteOffset ?? 0, b.byteLength).slice();
        one.parts.set(k, [message, bytes]);
        deliver(id, one);
      }
      if (gap) {
        plan(30);
        return;
      }
    }
    const pause = confirmed === said ? 150 : Math.max(150, said_at + wait - performance.now());
    plan(pause);
  };
  model.on("msg:custom", hear);

  const ask = (path, {method = "GET", body = null, signal = null, more = {}, buffers} = {}) => new Promise((done, fail) => {
    const id = ++last_id;
    const one = {done, parts: new Map(), next: 0, to: null, repeat: null};
    const request = {method, id, path, body, ...more};
    answers.set(id, one);
    let times = 0;
    const repeat = () => {
      if (times < REPEAT_MS.length && !closed) {
        one.repeat = setTimeout(() => { send(request, buffers); repeat(); }, REPEAT_MS[times++]);
      }
    };
    signal?.addEventListener("abort", () => {
      if (answers.delete(id)) {
        clearTimeout(one.repeat);
        send({method: "STOP", id});
        fail(signal.reason);
        try { one.to?.error(signal.reason); } catch { /* it has ended */ }
      }
    });
    send(request, buffers);
    repeat();
  });
  const close = () => {
    if (!closed) {
      closed = true;
      clearTimeout(timer);
      answers.forEach((one) => clearTimeout(one.repeat));
      model.off("msg:custom", hear);
      for (const ms of [0, 1000, 4000]) { // one may be lost, and nobody answers
        setTimeout(send, ms, {method: "GONE"});
      }
    }
  };
  return {ask, close, is_closed: () => closed};
}

/// Send a picture (or a text that says why there is none) in parts, a few at a time.
async function send_picture(channel, path, body, whole) {
  const bytes = typeof body === "string" ? new TextEncoder().encode(body).buffer : await body.arrayBuffer();
  const parts = Math.max(Math.ceil(bytes.byteLength / PART), 1);
  let next = 0, answer = null;
  const some = async () => {
    while (next < parts) {
      const part = next++;
      answer = await channel.ask(path, {method: "POST", more: {part, parts, whole},
                                        buffers: [bytes.slice(part * PART, (part + 1) * PART)]});
    }
  };
  await Promise.all([some(), some(), some()]);
  return answer;
}

const script = (text) => URL.createObjectURL(new Blob([text], {type: "text/javascript"}));

/// The text with this in place of that, which must be there
function put(text, that, by) {
  if (!text.includes(that)) {
    throw new Error(`the page's program has no ${that}`);
  }
  return text.replaceAll(that, by);
}

async function render({model, el}) {
  const box = document.createElement("div");
  const width = model.get("width");
  // The strip below the frame leaves the corner, which makes it taller, to the mouse
  box.style.cssText = `position: relative; resize: vertical; overflow: hidden; box-sizing: border-box;
    width: ${width > 0 ? `${width}px` : "100%"}; height: ${model.get("height") + 12}px;
    min-height: 150px; padding-bottom: 12px`;
  const message = document.createElement("div");
  message.style.cssText = `position: absolute; inset: 0 0 12px; display: grid; place-content: center;
    padding: 20px; background: #101418; color: #d8dee4; font: 14px system-ui, sans-serif`;
  box.append(message);
  el.append(box);

  let channel = null, frame = null, over = false;
  const kept = new Map(); // path -> [bytes, headers]: files that stay as they are
  const get = async (mine, path, options) => {
    if (!/^(data\/.*|\w+\.\w+)$/.test(path)) {
      return mine.ask(path, options);
    }
    if (!kept.has(path)) {
      const answer = await mine.ask(path, options);
      if (answer.ok) {
        answer.clone().arrayBuffer().then((bytes) => kept.set(path, [bytes, answer.headers]), () => {});
      }
      return answer;
    }
    const [bytes, headers] = kept.get(path);
    return new Response(bytes, {headers});
  };
  /// A frame with the page, whose program is at the address `page`
  const make_frame = (mine, html, page, more) => {
    const made = document.createElement("iframe");
    made.mapglobe = { // index.html takes it from here
      page, base: BASE, ...more,
      fetch: (address, options = {}) => {
        if (!String(address).startsWith(BASE)) {
          return fetch(address, options);
        }
        if (mine.is_closed()) {
          // The notebook took the cell off its page, and has put it back: the frame loads anew
          if (mine === channel) {
            show();
          }
          return new Promise(() => {});
        }
        const path = String(address).slice(BASE.length);
        if (options.method === "POST" && path.startsWith("pictures/")) {
          return send_picture(mine, path, options.body, options.headers?.["X-Globe-Whole"] !== "0");
        }
        return get(mine, path, options);
      },
    };
    made.srcdoc = html;
    return made;
  };
  const show = async () => {
    channel?.close();
    frame?.remove();
    if (over) {
      return;
    }
    let draw = () => {}; // once the globe is shown
    const mine = channel = open_channel(model, show, (id) => draw(id));
    message.style.display = "grid";
    message.textContent = "";
    const late = setTimeout(() => {
      message.textContent = "Waiting for Python. The globe comes when the cells that run have "
        + "ended. If none runs, run this cell again.";
    }, 3000);
    try {
      const [html, page, controls, program] = await Promise.all(
        ["index.html", "globe_page.js", "globe_controls.js", "mapglobe_page.js"].map(async (name) => {
          const answer = await get(mine, name);
          if (!answer.ok) {
            throw new Error(`${name}: ${answer.status}`);
          }
          return answer.text();
        }));
      if (mine !== channel || over) {
        return; // begun again meanwhile
      }
      // Scripts that have no address of their own cannot find each other by name
      const with_controls = put(page, '"./globe_controls.js"', JSON.stringify(script(controls)));
      const whole = put(with_controls, '"./mapglobe_page.js"', JSON.stringify(
        script(put(program, "import.meta.url", JSON.stringify(BASE)))));
      const address = script(whole);
      frame = make_frame(mine, html, address, {again: show, gone: mine.close});
      frame.title = "MapGlobe";
      frame.allow = "fullscreen";
      frame.allowFullscreen = true;
      frame.style.cssText = "width: 100%; height: 100%; border: 0; display: block";
      box.append(frame);
      const drawn = new Set();
      draw = (id) => {
        if (drawn.has(id)) {
          return;
        }
        drawn.add(id);
        // On the page itself: the cell may be out of sight
        const hidden = make_frame(mine, html, address, {picture: id});
        hidden.setAttribute("aria-hidden", "true");
        hidden.tabIndex = -1;
        hidden.style.cssText = "position: fixed; left: -20000px; top: 0; border: 0; pointer-events: none";
        const {fetch: ask} = hidden.mapglobe;
        hidden.mapglobe.fetch = async (at, options) => {
          try {
            return await ask(at, options);
          } finally {
            if (options?.method === "POST") {
              setTimeout(() => hidden.remove()); // it has been sent
            }
          }
        };
        document.body.append(hidden);
      };
      message.style.display = "none";
    } catch (error) {
      console.error(error);
      message.textContent = `The globe cannot be shown: ${error.message}`;
    } finally {
      clearTimeout(late);
    }
  };
  // Jupyter tells its widgets that their Python is restarted
  const lost = () => {
    (frame?.contentDocument?.getElementById("message") ?? message).textContent =
      "Python was restarted. Run the cell again for a globe that it steers.";
  };
  model.on("comm_live_update", lost);
  show();
  return () => {
    over = true;
    model.off("comm_live_update", lost);
    channel?.close();
  };
}

export default {render};
