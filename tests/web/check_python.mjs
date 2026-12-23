// mapglobe.Globe, the Python package's globe that a browser draws, checked in a real browser
// without a window:
//
//   node tests/web/check_python.mjs [build/web/web/page] [--python "py -3.14"] [--qt]
//        [--pictures folder] [--browser path] [--software]
//
// python_globe.py, beside this, is the Python program. With --qt the pictures are held
// against the ones the same calls give in mapglobe.qt's OffscreenGlobe (it needs PySide6).

import {spawn} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {request} from 'node:http';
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
const PAGE = resolve(args[0] ?? 'build/web/web/page');
const PROGRAM = resolve(import.meta.dirname, 'python_globe.py');
const SIZE = {width: 1000, height: 700};
const temporary = mkdtempSync(join(tmpdir(), 'mapglobe-python-'));
const say = (ok, what) => { if (!ok) { throw new Error(what); } };
const same = (a, b, off = 1e-9) => Math.abs(a - b) <= off;

/// python_globe.py started; run(code) gives the value of the code's last line
async function start_program(name) {
  const folder = join(temporary, name);
  mkdirSync(folder, {recursive: true});
  const program = spawn(python, [...python_args, '-B', '-X', 'utf8', PROGRAM, 'serve', folder],
    {env: {...process.env, MAPGLOBE_WEB_DIR: PAGE}, stdio: ['pipe', 'pipe', 'pipe']});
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
for (const scene of ['objects', 'night']) {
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
    await pause(300);
    await settle(python);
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
  for (let k = 0; k < 60; ++k) {
    const all = await python.run(`[[None if isinstance(v, float) and math.isnan(v) else v for v in h] for h in heard if h[0] == "${name}"]`);
    if (all.length > 0) {
      return all;
    }
    await pause(50);
  }
  throw new Error(`${name} was not heard`);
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
    await python.run('globe.fly_to(60.0, 10.0, 8e6, duration=1.0)');
    await pause(500);
    const between = await python.run('globe.view_state()["lon"]');
    say(between > turned.lon + 1 && between < 59, `on the way Python has lon ${between}`);
    await settle(python);
    say(same(await python.run('globe.view_state()["lon"]'), 60, 1e-3), 'the flight did not arrive');
    // The page loaded again is where the user left it
    await drag(page, [500, 350], [400, 350]);
    await settle(python);
    const left = await python.run('globe.view_state()');
    await page.call('Page.reload');
    await pause(500);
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
    await pause(300);
    const ruler = await python.run('globe.ruler()');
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
    python = await start_program(name.replaceAll(' ', '-'));
    const open = async () => {
      pages.push(await browser.open(python.address, SIZE));
      const count = pages.length;
      while (await python.run('globe.page_count()') < count) {
        say(Date.now() - start < 60000, `the page did not come: ${pages.at(-1).said.join('; ')}`);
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
