// A globe on a page, steered by a Python program (mapglobe.Globe): the calls come in one
// long answer from the program's own small server, and what the user does goes back to it.

import {add_controls} from "./globe_controls.js";
import make_program from "./mapglobe_page.js";

const REPORT_MS = 100; // how often the globe is looked at for news of itself

/// The bytes of the long answer in pieces of whole messages: each piece begins with its
/// length (4 bytes); an empty one only says that the program is there.
async function* pieces(reader) {
  let parts = [], have = 0;
  const take = async (size) => {
    while (have < size) {
      const {done, value} = await reader.read();
      if (done) {
        return null;
      }
      parts.push(value);
      have += value.length;
    }
    const all = parts.length === 1 ? parts[0] : new Uint8Array(have);
    if (parts.length > 1) {
      let at = 0;
      for (const part of parts) {
        all.set(part, at);
        at += part.length;
      }
    }
    parts = [all.subarray(size)];
    have -= size;
    return all.subarray(0, size);
  };
  for (;;) {
    const head = await take(4);
    const size = head && new DataView(head.buffer, head.byteOffset, 4).getUint32(0, true);
    const piece = head && await take(size);
    if (!piece) {
      return;
    }
    if (size > 0) {
      yield piece;
    }
  }
}

/// Show the globe on the canvas this CSS selector finds. base: the server's address, ending
/// in "/". say(text) shows a message to the user ("": none).
export async function show_globe(canvas, base, say = () => {}) {
  const [answer, program] = await Promise.all([fetch(`${base}calls`), make_program()]);
  if (!answer.ok) {
    throw new Error(`the program answered ${answer.status}`);
  }
  const number = answer.headers.get("X-Globe-Page");
  const failure = program.ccall("page_start", "string", ["string", "string"],
                                [canvas, `${base}data/`]);
  if (failure) {
    throw new Error(failure);
  }
  const element = document.querySelector(canvas);
  const asked = []; // of the panel's switches, for the next report
  const show_view = answer.headers.get("X-Globe-Controls") === "1"
    ? add_controls(element.parentElement, {
      key: (name) => { program.ccall("page_key", null, ["string"], [name]); },
      ask: (...what) => { asked.push(what); report(); },
    }) : null;
  const show_maps = () => show_view?.maps(JSON.parse(program.ccall("page_maps", "string")));
  show_maps();
  let applied = 0, told = "", sending = false, again = false, over = false;

  const report = async () => {
    if (sending || over) {
      again = true;
      return;
    }
    sending = true;
    do {
      again = false;
      const view = program.ccall("page_view", "string", ["number", "number"],
                                 [element.clientWidth, element.clientHeight]);
      show_view?.view(JSON.parse(view));
      const events = JSON.stringify([...JSON.parse(program.ccall("page_events", "string")),
                                     ...asked.splice(0)]);
      const news = `"applied": ${applied}, "view": ${view}`;
      if (events === "[]" && news === told) {
        break;
      }
      told = news;
      try {
        await fetch(`${base}events/${number}`, {method: "POST", body: `{"events": ${events}, ${news}}`,
                                                headers: {"Content-Type": "application/json"}});
      } catch {
        break; // the long answer ends too, and says so
      }
    } while (again && !over);
    sending = false;
  };
  program.onglobeevent = () => queueMicrotask(report);
  const timer = setInterval(report, REPORT_MS);
  addEventListener("pagehide", () => navigator.sendBeacon(`${base}events/${number}`, "null"));
  addEventListener("pageshow", ({persisted}) => persisted && location.reload()); // come back to

  try {
    for await (const piece of pieces(answer.body.getReader())) {
      const at = program._malloc(piece.length);
      program.HEAPU8.set(piece, at);
      const failed = program.ccall("page_apply", "string", ["number", "number"], [at, piece.length]);
      program._free(at);
      if (failed) {
        console.error(failed);
      }
      show_maps();
      applied += piece.length;
      queueMicrotask(report);
    }
  } catch (error) {
    console.info(`The connection ended: ${error.message}`);
  }
  over = true;
  clearInterval(timer);
  // Let go because it read too slowly, the program is still there: begin again
  if (await fetch(`${base}there`).then((a) => a.ok, () => false)) {
    location.reload();
    return;
  }
  say("The program that steers this globe has ended.");
}
