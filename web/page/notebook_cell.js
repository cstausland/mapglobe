// The globe's page in a notebook's cell when Python runs on another computer: a widget
// (anywidget). The page is the usual one, in a frame; what it fetches from the globe's server
// goes over the notebook's own channel instead, to mapglobe/_channel.py, which says why the
// messages have numbers.

const BASE = "https://globe.invalid/"; // nothing is there: channel_fetch takes these addresses
const REPEAT_MS = [1500, 3000, 6000, 12000, 24000, 48000]; // a request without an answer is made again

/// The channel of one page. again(): begin again, as another page.
function open_channel(model, again) {
  const view = Array.from(crypto.getRandomValues(new Uint32Array(4)), (n) => n.toString(36)).join("-");
  const answers = new Map(); // id -> an answer that is awaited, or on its way
  let last_id = 0, closed = false;
  // Of the numbered messages: all up to `whole` have come, and those of `beyond`
  let whole = 0, last = 0;
  const beyond = new Set();
  // What has come is said now and then. While a cell runs nobody hears it, and it would only
  // pile up: until Python confirms the last time, the pauses grow
  let said = 0, confirmed = 0, said_at = -Infinity, wait = 300, timer = null, due = Infinity;

  const send = (message) => { model.send({view, ...message}); };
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

  const ask = (path, {method = "GET", body = null, signal = null} = {}) => new Promise((done, fail) => {
    const id = ++last_id;
    const one = {done, parts: new Map(), next: 0, to: null, repeat: null};
    const request = {method, id, path, body};
    answers.set(id, one);
    let times = 0;
    const repeat = () => {
      if (times < REPEAT_MS.length && !closed) {
        one.repeat = setTimeout(() => { send(request); repeat(); }, REPEAT_MS[times++]);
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
    send(request);
    repeat();
  });
  const close = () => {
    if (!closed) {
      closed = true;
      clearTimeout(timer);
      answers.forEach((one) => clearTimeout(one.repeat));
      model.off("msg:custom", hear);
      send({method: "GONE"});
    }
  };
  return {ask, close};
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
  const show = async () => {
    channel?.close();
    frame?.remove();
    if (over) {
      return;
    }
    const mine = channel = open_channel(model, show);
    message.style.display = "grid";
    message.textContent = "";
    const late = setTimeout(() => {
      message.textContent = "Waiting for Python. The globe comes when the cells that run have "
        + "ended. If none runs, run this cell again.";
    }, 3000);
    try {
      const [html, page, controls, program] = await Promise.all(
        ["index.html", "globe_page.js", "globe_controls.js", "mapglobe_page.js"].map(async (name) => {
          const answer = await mine.ask(name);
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
      frame = document.createElement("iframe");
      frame.mapglobe = { // index.html takes it from here
        page: script(whole), base: BASE, again: show, gone: mine.close,
        fetch: (address, options) => (String(address).startsWith(BASE)
          ? mine.ask(String(address).slice(BASE.length), options) : fetch(address, options)),
      };
      frame.title = "MapGlobe";
      frame.allow = "fullscreen";
      frame.allowFullscreen = true;
      frame.style.cssText = "width: 100%; height: 100%; border: 0; display: block";
      frame.srcdoc = html;
      box.append(frame);
      message.style.display = "none";
    } catch (error) {
      console.error(error);
      message.textContent = `The globe cannot be shown: ${error.message}`;
    } finally {
      clearTimeout(late);
    }
  };
  show();
  return () => {
    over = true;
    channel?.close();
  };
}

export default {render};
