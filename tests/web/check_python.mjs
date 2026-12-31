// mapglobe.Globe, the Python package's globe that a browser draws, checked in a real browser
// without a window:
//
//   node tests/web/check_python.mjs [build/web/web/page] [--python "py -3.14"] [--qt]
//        [--pictures folder] [--browser path] [--software] [--installed]
//
// python_globe.py, beside this, is the Python program. With --qt the pictures are held
// against the ones the same calls give in mapglobe.qt's OffscreenGlobe (it needs PySide6).
// With --installed the page is the one in the installed package.

import {spawn} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {createServer, request} from 'node:http';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {createInterface} from 'node:readline';
import {colours, differ, drag, graphics_flags, mouse, pause, start_browser} from './browser.mjs';

const args = process.argv.slice(2);
const option = (name) => { const i = args.indexOf(name); return i < 0 ? null : args.splice(i, 2)[1]; };
const flag = (name) => { const i = args.indexOf(name); return i >= 0 && args.splice(i, 1).length > 0; };
const [python, ...python_args] = (option('--python') ?? (process.platform === 'win32' ? 'py -3.14' : 'python3')).split(' ');
const pictures = option('--pictures');
const browser_path = option('--browser');
const with_qt = flag('--qt');
const software = flag('--software');
const installed = flag('--installed');
const PAGE = resolve(args[0] ?? 'build/web/web/page');
const PROGRAM = resolve(import.meta.dirname, 'python_globe.py');
const SIZE = {width: 1000, height: 700};
const temporary = mkdtempSync(join(tmpdir(), 'mapglobe-python-'));
const say = (ok, what) => { if (!ok) { throw new Error(what); } };
const same = (a, b, off = 1e-9) => Math.abs(a - b) <= off;

/// python_globe.py started; run(code) gives the value of the code's last line
async function start_program(name, bare) {
  const folder = join(temporary, name);
  mkdirSync(folder, {recursive: true});
  const program = spawn(python, [...python_args, '-B', '-X', 'utf8', PROGRAM, 'serve', folder, ...(bare ? ['bare'] : [])],
    {env: {...process.env, MAPGLOBE_WEB_DIR: installed ? '' : PAGE}, stdio: ['pipe', 'pipe', 'pipe']});
  let complaints = '';
  program.stderr.on('data', (data) => { complaints += data; });
  const lines = createInterface({input: program.stdout})[Symbol.asyncIterator]();
  const next = async () => {
    const {value, done} = await lines.next();
    if (done) {
      throw new Error(`the Python program ended: ${complaints}`);
    }
    return JSON.parse(value);
  };
  const address = await next();
  const run = async (code) => {
    program.stdin.write(`${JSON.stringify(code)}\n`);
    const answer = await next();
    if (answer.error) {
      throw new Error(answer.error);
    }
    return answer.value;
  };
  const gone = new Promise((done) => program.on('exit', done));
  return {address, run, complaints: () => complaints,
    stop: async () => { program.stdin.end(); await gone; }};
}

const settle = async (python) =>
  say(await python.run(`globe.settle(${software ? 120000 : 30000})`), 'the globe did not settle');

/// Asks until the answer is a right one, and gives the last: a slow computer takes its time
async function until(ask, right) {
  const start = Date.now();
  let answer = await ask();
  while (!right(answer) && Date.now() - start < (software ? 60000 : 10000)) {
    await pause(50);
    answer = await ask();
  }
  return answer;
}

async function qt_picture(scene) {
  const folder = join(temporary, `qt ${scene}`);
  mkdirSync(folder, {recursive: true});
  const file = join(folder, 'drawn.png');
  const program = spawn(python, [...python_args, '-B', PROGRAM, 'picture', scene, file, folder],
    {env: {...process.env, QT_ENABLE_HIGHDPI_SCALING: '0'}, stdio: ['ignore', 'inherit', 'inherit']});
  say(await new Promise((done) => program.on('exit', done)) === 0, 'Qt drew no picture');
  return readFileSync(file);
}

const keep = (name, picture) => {
  if (pictures) {
    writeFileSync(join(pictures, `${name}.png`), picture);
  }
};

const CHECKS = {};
for (const scene of ['objects', 'night', 'maps']) {
  CHECKS[`the scene ${scene}`] = async (python, open) => {
    // One page sees each call as it is made, the other comes after them all
    const early = await open();
    await settle(python);
    await python.run(`show("${scene}")`);
    await settle(python);
    const first = await early.picture();
    keep(scene, first);
    say(await colours(early, first) > 100, 'the picture is empty');
    const late = await open();
    // settle() is content with one page
    for (const start = Date.now(); !await python.run('len(globe._reports) == 2 and ' +
      'all(r["applied"] >= globe._pages[n].sent() and not r["view"]["busy"] for n, r in list(globe._reports.items()))');) {
      say(Date.now() - start < (software ? 120000 : 30000), 'the late page did not settle');
      await pause(50);
    }
    const second = await late.picture();
    keep(`${scene}.late`, second);
    const apart = await differ(late, first, second);
    say(apart <= 0.01, `${apart.toFixed(4)} % of the pixels differ in a page opened late`);
    if (!with_qt) {
      return `a late page: ${apart.toFixed(4)} %`;
    }
    const qt = await qt_picture(scene);
    keep(`${scene}.qt`, qt);
    const off = await differ(late, first, qt);
    say(off <= 0.3, `${off.toFixed(4)} % of the pixels differ from Qt's`);
    return `${off.toFixed(4)} % of the pixels differ from Qt's, ${apart.toFixed(4)} % in a late page`;
  };
}

const heard = async (python, name) => {
  const all = await until(() => python.run(`[[None if isinstance(v, float) and math.isnan(v) else v for v in h] for h in heard if h[0] == "${name}"]`),
    (calls) => calls.length > 0);
  say(all.length > 0, `${name} was not heard`);
  return all;
};
const click = async (page, x, y, more = {}) => {
  await mouse(page, 'mouseMoved', x, y);
  await mouse(page, 'mousePressed', x, y, {button: 'left', clickCount: 1, ...more});
  await mouse(page, 'mouseReleased', x, y, {button: 'left', clickCount: 1, ...more});
};
const DISC = `globe.add_object(mapglobe.ShapeItem([mapglobe.circle(10.0, 50.0, 300000.0)], closed=True,
    fill_colour="#c02020"), 'a "disc" æ')
globe.fly_to(10.0, 50.0, 6e6, duration=0.0)`;

Object.assign(CHECKS, {
  'clicks reach Python': async (python, open) => {
    const page = await open();
    await python.run(`globe.set_double_click_zoom(False)\n${DISC}`);
    await settle(python);
    await click(page, 500, 350);
    say((await heard(python, 'objectClicked'))[0][1] === 'a "disc" æ', 'another object was clicked');
    say((await heard(python, 'objectHovered'))[0][1] === 'a "disc" æ', 'another object was hovered over');
    await click(page, 500, 500);
    const [, lon, lat] = (await heard(python, 'emptyClicked'))[0];
    say(same(lon, 10, 0.1) && lat < 47 && lat > 30, `clicked at ${lon}, ${lat}`);
    await mouse(page, 'mousePressed', 3, 3, {button: 'right', clickCount: 1});
    await mouse(page, 'mouseReleased', 3, 3, {button: 'right', clickCount: 1});
    await heard(python, 'contextMenuRequested');
    say(await python.run(`h = [h for h in heard if h[0] == "contextMenuRequested"][0]
h[1] == "" and math.isnan(h[2]) and h[4] == (3, 3)`), 'the menu is asked for at another place');
  },
  'the camera is one': async (python, open) => {
    const page = await open();
    await python.run('globe.fly_to(10.0, 50.0, 6e6, duration=0.0)');
    await settle(python);
    const before = await python.run('globe.view_state()');
    say(same(before.lon, 10, 1e-6), `Python has lon ${before.lon}`);
    await drag(page, [500, 350], [300, 350]);
    await settle(python);
    const turned = await python.run('globe.view_state()');
    say(turned.lon > 15, `Python has lon ${turned.lon} after the drag`);
    // A flight, and Python hears where it is on the way
    await python.run(`globe.fly_to(60.0, 10.0, 8e6, duration=${software ? 10 : 1}.0)`);
    const between = await until(() => python.run('globe.view_state()["lon"]'), 
      (lon) => lon > turned.lon + 1 && lon < 59); // until the page says, it is where the flight goes
    say(between > turned.lon + 1 && between < 59, `on the way Python has lon ${between}`);
    await settle(python);
    say(same(await python.run('globe.view_state()["lon"]'), 60, 1e-3), 'the flight did not arrive');
    // The page loaded again is where the user left it
    await drag(page, [500, 350], [400, 350]);
    await settle(python);
    const left = await python.run('globe.view_state()');
    await page.call('Page.reload');
    say(await until(() => python.run('globe._last_page'), (last) => last === 2) === 2, 'the page did not come again');
    await settle(python);
    const again = await python.run('globe.view_state()');
    say(same(left.lon, again.lon, 1e-6) && same(left.height, again.height, 1), `${left.lon} -> ${again.lon}`);
    say(await python.run('globe.page_count()') === 1, 'the page that went is still counted');
  },
  'handles and the ruler': async (python, open) => {
    const page = await open();
    await python.run(`globe.fly_to(10.0, 50.0, 6e6, duration=0.0)
globe.set_handles([("h", 10.0, 50.0, "square")])`);
    await settle(python);
    await drag(page, [500, 350], [560, 350]);
    await heard(python, 'handleDragged');
    const [, id, lon] = (await heard(python, 'handleReleased'))[0];
    say(id === 'h' && lon > 12, `released ${id} at ${lon}`);
    await python.run('globe.clear_handles()\nglobe.set_ruler_enabled(True)');
    await settle(python);
    await click(page, 400, 350);
    await click(page, 600, 350);
    await heard(python, 'rulerChanged');
    const ruler = await until(() => python.run('globe.ruler()'), (r) => r !== null && r[4] > 1e6);
    say(ruler !== null && ruler[4] > 1e6 && ruler[4] < 5e6, `Python's ruler: ${ruler}`);
  },
  'many moves a second': async (python, open) => {
    await open();
    await python.run(`ids = ["s%d" % k for k in range(200)]
for k, i in enumerate(ids):
    globe.add_object(mapglobe.SphereItem(k * 0.1, 50.0, 1e5, radius=20000.0), i)
globe.fly_to(10.0, 50.0, 6e6, duration=0.0)`);
    await settle(python);
    const seconds = await python.run(`import time
start = time.perf_counter()
for n in range(300):
    globe.set_object_poses(ids, np.arange(200) * 0.1 + n * 0.01, np.full(200, 50.0), np.full(200, 1e5))
assert globe.settle()
time.perf_counter() - start`);
    say(seconds < (software ? 60 : 5), `${seconds.toFixed(2)} s`);
    return `300 x 200 objects moved and shown in ${seconds.toFixed(2)} s`;
  },
  'only who knows the address': async (python) => {
    const address = new URL(python.address);
    const ask = (path, headers = {}, method = 'GET') => new Promise((done, failed) => {
      const asked = request({host: '127.0.0.1', port: address.port, path, headers, method}, (answer) => {
        answer.resume();
        done(answer.statusCode);
      });
      asked.on('error', failed);
      asked.end();
    });
    const inside = address.pathname;
    say(await ask(inside) === 200, 'the page is not there');
    say(await ask('/') === 404 && await ask('/calls') === 404 && await ask('/wrong/calls') === 404,
      'an address without the secret was answered');
    say(await ask(`${inside}there`, {Host: 'example.com'}) === 404, 'another host name was answered');
    say(await ask(`${inside}there`, {Origin: 'http://example.com'}) === 404, 'another site was answered');
    say(await ask(`${inside}data/../index.html`) === 404 && await ask(`${inside}..%2f..%2fpyproject.toml`) === 404,
      'a path out of the folder was answered');
    say(await ask(`${inside}events/1`, {'Content-Length': 0}, 'POST') === 400, 'an empty report was taken');
  },
  'the panel': async (python, open) => {
    const page = await open();
    const press = async (label) => {
      const [x, y] = await page.run(`(() => { const r = [...document.querySelectorAll(".controls button, .controls label")]
        .find((e) => (e.title || e.textContent) === "${label}").getBoundingClientRect();
        return [r.x + r.width / 2, r.y + r.height / 2]; })()`);
      await click(page, x, y);
    };
    await python.run('globe.fly_to(10.0, 50.0, 6e6, heading=90.0, duration=0.0)');
    await settle(python);
    const view = () => python.run('globe.view_state()');
    const before = await view();
    await press('Zoom in');
    await until(view, (v) => v.height < before.height * 0.9);
    await settle(python);
    const nearer = await view();
    say(nearer.height < before.height * 0.9, `${before.height} -> ${nearer.height}`);
    await press('Zoom out');
    const farther = await until(view, (v) => v.height > nearer.height * 1.05);
    say(farther.height > nearer.height * 1.05, `zoomed out to ${farther.height}`);
    await press('North up'); // it ends a zoom that is on its way
    const is_north = (v) => same(Math.min(v.heading, 360 - v.heading), 0, 0.01);
    const north = await until(view, is_north);
    say(is_north(north), `heading ${north.heading}`);
    await press('What is shown');
    for (const name of ['Lighting', 'Stars', 'Coastlines']) {
      await press(name);
    }
    say(await until(() => python.run('globe.lighting() and globe.stars() and not globe.terrain()'), (told) => told), 'Python was not told');
    await settle(python);
    const checked = () => page.run('[...document.querySelectorAll(".controls [aria-label=\\"The globe\\"] input")].map((b) => b.checked).join()');
    say(await checked() === 'true,false,true,true', `the switches: ${await checked()}`);
    keep('panel', await page.picture());
    // What Python and the keys change shows there too
    await python.run('globe.set_stars(False)');
    await page.run('document.getElementById("globe").focus()');
    for (const type of ['keyDown', 'keyUp']) {
      await page.call('Input.dispatchKeyEvent', {type, key: 'l', code: 'KeyL'});
    }
    await until(checked, (boxes) => boxes === 'false,false,false,true');
    say(await checked() === 'false,false,false,true', `the switches: ${await checked()}`);
    say(await python.run('not globe.lighting()'), 'Python was not told of the key');
    await click(page, 300, 600);
    say(await page.run('document.querySelector(".switches").hidden'), 'the list stays open');
    await press('Full screen');
    await page.until('document.fullscreenElement !== null', 'the full screen', 5000);
    await page.until('document.querySelector("[title=\\"Leave full screen\\"]") !== null', 'the way back', 5000);
    await press('Leave full screen');
    await page.until('document.fullscreenElement === null', 'the window again', 5000);
    say(await python.run('len([h for h in heard if h[0] == "objectClicked"])') === 0, 'a button was a click on the globe');
  },
  'the choice of maps': async (python, open) => {
    // Another server has the tiles that are not on this computer
    const asked = [];
    await python.run('tile(folder + "/green.png", (30, 180, 30), 0)');
    const green = readFileSync(join(temporary, 'the-choice-of-maps', 'green.png'));
    const other = createServer((ask, answer) => {
      asked.push([ask.url, ask.headers.referer]);
      answer.writeHead(200, {'content-type': 'image/png', 'access-control-allow-origin': '*'}).end(green);
    });
    await new Promise((ready) => other.listen(0, '127.0.0.1', ready));
    try {
      const page = await open();
      const labels = () => page.run('[...document.querySelectorAll(".controls [role=radiogroup] label, .controls [aria-label=\\"At the poles\\"] label")].map((l) => l.title + (l.querySelector("input").checked ? "*" : ""))');
      await settle(python);
      say(await page.run('document.querySelector(".controls [role=radiogroup]").hidden'), 'one map is a choice');
      await python.run(`globe.load_basemaps(make_maps(folder, "http://127.0.0.1:${other.address().port}"))
globe.fly_to(0.0, 0.0, 9e6, duration=0.0)`);
      await settle(python);
      const pick = async (what) => {
        const [x, y] = await page.run(`(() => { const r = [...document.querySelectorAll(".controls button, .controls label")]
          .find((e) => e.title.startsWith("${what}")).getBoundingClientRect(); return [r.x + 12, r.y + r.height / 2]; })()`);
        await click(page, x, y);
        await pause(200);
        await settle(python);
      };
      /// Which of red, green and blue is strongest west and east of the middle
      const strongest = async () => page.run(`(async () => {
        const image = await createImageBitmap(await (await fetch("data:image/png;base64,${(await page.picture()).toString('base64')}")).blob());
        const context = new OffscreenCanvas(1000, 700).getContext("2d", {willReadFrequently: true});
        context.drawImage(image, 0, 0);
        return [430, 570].map((x) => { const p = [...context.getImageData(x, 330, 1, 1).data].slice(0, 3);
          return "rgb"[p.indexOf(Math.max(...p))]; }).join("");
      })()`);
      await pick('What is shown');
      say(`${await labels()}` === 'Natural Earth*,The red map,Half a map with a title that is much too long for it,Ice', `the list: ${await labels()}`);
      await pick('The red map');
      say(await strongest() === 'rr', `the red map is ${await strongest()}`);
      say(asked.length === 0, 'another site was asked for tiles that are here');
      await pick('Ice');
      await pick('Half a map');
      say(`${await python.run('globe.layer_names()')}` === 'natural_earth,part,ice', `layers: ${await python.run('globe.layer_names()')}`);
      keep('maps.half', await page.picture());
      say(await strongest() === 'bg', `half a map is ${await strongest()}`);
      say(asked.length > 0 && asked.every(([url, from]) => /^\/[12]\/[1-3]\/[0-3].png$/.test(url) && from === new URL(python.address).origin + '/'),
        `asked for ${JSON.stringify(asked)}`);
      say((await labels()).filter((l) => l.endsWith('*')).length === 2, `the list: ${await labels()}`);
      keep('maps.panel', await page.picture());
      await pick('Ice');
      say(!(await labels()).includes('Ice*'), 'the ice stays');
      // Python chooses too
      await python.run('globe.set_basemap("red")');
      await settle(python);
      say((await labels())[1] === 'The red map*' && await strongest() === 'rr', `the list: ${await labels()}`);
      say(await python.run('globe.attribution()') === 'Red & Co | Made with Natural Earth', await python.run('globe.attribution()'));
    } finally {
      other.close();
    }
  },
  'a picture without a page': async (python, open) => {
    await python.run(`from mapglobe import _window as w
import subprocess as sp
w.app_browser = lambda shown=True: "${browser.path.replaceAll('\\', '/')}"
show("objects")`);
    say(await python.run('globe.page_count()') === 0, 'a page is open');
    const [drawn, width, height] = await python.run(`import base64
p = globe.picture(1000, 700)
[base64.b64encode(p.png).decode(), p.width, p.height]`);
    const page = await open();
    await python.run('globe.set_handles([])');
    await settle(python);
    say(width === 1000 && height === 700, `${width} x ${height}`);
    const small = await python.run('__import__("struct").unpack(">II", globe.picture(300, 200).png[16:24])');
    say(`${small}` === '300,200', `${small}`);
    // The same as an open page draws
    await python.run('globe.set_handles([("a", 10.15, 59.98, "square"), ("b", 10.18, 60.0, "square")])\nglobe.set_selected_handle("a")');
    await settle(python);
    await page.run('document.querySelector(".controls").hidden = true; document.querySelector(".controls").style.display = "none"');
    const shown = await page.picture();
    const picture = Buffer.from(drawn, 'base64');
    keep('picture', picture);
    const off = await differ(page, shown, picture);
    say(off <= 0.05, `${off.toFixed(4)} % of the pixels differ from a page's`);
    say(await python.run('globe.page_count()') === 1, 'the hidden page is counted');
    return `${off.toFixed(4)} % of the pixels differ from a page's`;
  },
  'a window of its own': async (python) => {
    // The browser is started as show() does it, but out of sight and with its own profile
    const profile = join(temporary, 'a-window-of-its-own', 'profile').replaceAll('\\', '/');
    await python.run(`from mapglobe import _window as w
start = w.subprocess.Popen
more = ["--headless=new", "--no-first-run", "--edge-skip-compat-layer-relaunch", "--user-data-dir=${profile}"]
w.app_browser = lambda: "${browser.path.replaceAll('\\', '/')}"
w.subprocess.Popen = lambda command, **how: start(command + more, **how)
globe.show(900, 600, block=False)`);
    try {
      await settle(python);
      const [width, height] = await python.run('[globe._view()["width"], globe._view()["height"]]');
      say(width > 850 && width <= 900 && height > 500 && height <= 600, `${width} x ${height}`);
    } finally {
      await python.run('w._started[0].kill()');
    }
    await python.run('w._started[0].wait()\nglobe.wait()'); // comes back: the window is gone
    say(await python.run('globe.page_count()') === 0, 'a page is left');
  },
  'in a notebook': async (python) => {
    const cell = await python.run('from mapglobe._window import notebook_html\nnotebook_html(globe.url, None, 400)');
    const notebook = createServer((_, answer) => answer.writeHead(200, {'content-type': 'text/html'})
      .end(`<!doctype html><body style="margin: 20px">${cell}<p>below</p></body>`));
    await new Promise((ready) => notebook.listen(0, '127.0.0.1', ready));
    const page = await browser.open(`http://localhost:${notebook.address().port}/`, SIZE);
    try {
      await settle(python);
      const size = () => python.run('[globe._view()["width"], globe._view()["height"]]');
      say(`${await size()}` === '960,400', `the globe is ${await size()}`);
      say(await colours(page, await page.picture()) > 100, 'the picture is empty');
      await drag(page, [975, 427], [975, 577]);
      const taller = await until(size, ([, height]) => same(height, 550, 5)); // on the way until then
      await settle(python);
      keep('notebook', await page.picture());
      say(same(taller[1], 550, 5), `dragged taller, the globe is ${taller}`);
      return `dragged from 400 to ${taller[1]} pixels high`;
    } finally {
      await page.close();
      notebook.close();
    }
  },
  'in a cell on another computer': async (python) => {
    // Of 100 messages 10 are lost on the way to the page, and 5 on the way from it
    const url = await python.run('notebook = Notebook(globe, (10, 5))\n' +
      'globe.add_object(mapglobe.LabelItem(10.0, 60.0, "a label"), "label")\n' +
      'globe.fly_to(10.0, 60.0, 2e6, duration=0.0)\nnotebook.url');
    const page = await browser.open(url, SIZE);
    try {
      await settle(python);
      say(await colours(page, await page.picture()) > 100, 'the picture is empty');
      const count = () => python.run('sum(h[0] == "objectClicked" for h in heard)');
      for (let i = 1; i <= 12; ++i) {
        await mouse(page, 'mouseMoved', 500, 220);
        await mouse(page, 'mousePressed', 500, 220, {button: 'left', clickCount: 1});
        await mouse(page, 'mouseReleased', 500, 220, {button: 'left', clickCount: 1});
        say(await until(count, (n) => n >= i) === i, `click ${i} was heard ${await count()} times`);
        await mouse(page, 'mouseMoved', 300, 300);
      }
      // A running cell moves the label, and hears nothing
      await python.run('import time\nwith notebook.busy:\n    for i in range(100):\n' +
        '        globe.add_object(mapglobe.LabelItem(10.0 + i * 0.05, 60.0, "a label"), "label")\n' +
        '        time.sleep(0.05)\n    time.sleep(1)\n1');
      await settle(python);
      // Pictures, which the cell's page draws where Python has no browser of its own
      await python.run('from mapglobe import _window as w\nw.app_browser = lambda shown=True: None\n1');
      const [drawn, small] = await python.run(`import base64
p, q = globe.picture(1000, 700), globe.picture(300, 200)
[base64.b64encode(p.png).decode(), [q.width, q.height]]`);
      await python.run(`w.app_browser = lambda shown=True: "${browser.path.replaceAll('\\', '/')}"\n1`);
      const usual = await python.run('base64.b64encode(globe.picture(1000, 700).png).decode()');
      keep('cell_picture', Buffer.from(drawn, 'base64'));
      const off = await differ(page, Buffer.from(usual, 'base64'), Buffer.from(drawn, 'base64'));
      say(off <= 0.05 && `${small}` === '300,200', `${off} % of the picture's pixels differ, ${small}`);
      await page.until('document.querySelectorAll("iframe").length === 1', 'the hidden frames to go');
      // Taken off the page and put back, as some notebooks do with a cell out of sight
      await page.run(`{ const cell = document.getElementById('cell'), box = cell.firstChild;
        box.remove(); setTimeout(() => cell.append(box), 200); 1 }`);
      await pause(500);
      await page.until(`document.querySelector('iframe')?.contentDocument?.querySelector('.controls')`, 'the globe put back');
      await settle(python);
      // Python has let go of the page: it begins again
      await python.run('notebook.channel._drop(next(iter(notebook.channel._views)))');
      await mouse(page, 'mouseMoved', 500, 300);
      await settle(python);
      keep('cell', await page.picture());
      const missed = await python.run('[notebook.sent, *notebook.missed]');
      say(missed[1] > 5 && missed[2] > 0, `only ${missed} were lost`);
      await python.run('globe.close()');
      await page.until(`document.querySelector('iframe').contentDocument.getElementById('message').textContent.includes('has ended')`,
        'the word that the program has ended');
      await page.run('end()');
      return `${missed[1]} of ${missed[0]} messages to the page were lost, and ${missed[2]} from it`;
    } finally {
      await page.close();
    }
  },
  'a browser without WebGL 2 says what to do': async (python) => {
    // As one that has turned its graphics off after a fault
    const other = await start_browser(browser_path, ['--disable-gpu', '--disable-software-rasterizer']);
    try {
      const page = await other.open(python.address, {width: 480, height: 320});
      await page.until('document.getElementById("message")?.textContent', 'the message');
      const text = await page.run('document.getElementById("message").textContent');
      say(text.includes('restart the browser') && /The browser says: \S/.test(text), `said: "${text}"`);
      const [left, top, right, bottom] = await page.run(
        '(({left, top, right, bottom}) => [left, top, right, bottom])(document.getElementById("message").getBoundingClientRect())');
      say(left >= 0 && top >= 0 && right <= 480 && bottom <= 320, `the message is at ${[left, top, right, bottom]}`);
      keep('no graphics', await page.picture());
      return text.split('The browser says: ')[1].slice(0, 60);
    } finally {
      await other.stop();
    }
  },
  'the program ends': async (python, open) => {
    const page = await open();
    await settle(python);
    await python.run('globe.close()');
    await page.until('document.getElementById("message").textContent.includes("ended")', 'the message', 15000);
    page.said.length = 0; // the browser says that nobody answers
  },
});

if (pictures) {
  mkdirSync(pictures, {recursive: true});
}
const browser = await start_browser(browser_path, graphics_flags(software));
let failed = 0;
const check = async ([name, run]) => {
  const start = Date.now();
  const pages = [];
  let python = null;
  try {
    python = await start_program(name.replaceAll(' ', '-'), name.startsWith('the scene'));
    const open = async () => {
      pages.push(await browser.open(python.address, SIZE));
      const count = pages.length;
      while (await python.run('globe.page_count()') < count) {
        say(Date.now() - start < (software ? 150000 : 60000), `the page did not come: ${pages.at(-1).said.join('; ')}`);
        await pause(50);
      }
      return pages.at(-1);
    };
    const note = await run(python, open);
    const said = pages.flatMap((page) => page.said).filter((text) => !text.includes('GPU stall due to ReadPixels'));
    say(said.length === 0, `the console said: ${said.join('; ')}`);
    say(python.complaints() === '', `Python said: ${python.complaints()}`);
    console.log(`ok      ${name}${note ? `: ${note}` : ''} (${Date.now() - start} ms)`);
  } catch (error) {
    failed += 1;
    console.log(`FAILED  ${name}: ${error.message} ${python?.complaints() ?? ''}`);
  }
  await Promise.all(pages.map((page) => page.close().catch(() => {})));
  await python?.stop();
};
// Four at a time
const waiting = Object.entries(CHECKS);
const count = waiting.length;
await Promise.all([1, 2, 3, 4].map(async () => {
  while (waiting.length > 0) {
    await check(waiting.shift());
  }
}));
await browser.stop();
rmSync(temporary, {recursive: true, force: true});
console.log(failed === 0 ? `all ${count} pass` : `${failed} of ${count} failed`);
process.exit(failed === 0 ? 0 : 1);
