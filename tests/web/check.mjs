// The globe in a web page without Qt, checked in a real browser without a window:
//
//   node tests/web/check.mjs [build/web/web] [--snapshot mapglobe_snapshot.exe]
//        [--pictures folder] [--only name] [--browser path] [--software]
//
// It serves the demo page's folder and opens it once for each check, all at the same time.
// With --snapshot the page's pictures are held against the ones Qt's globe draws.
// --software draws on the CPU, for a computer without a GPU. Exits with 0 when all pass.

import {execFile} from 'node:child_process';
import {existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join, resolve} from 'node:path';
import {promisify} from 'node:util';
import {crc32, deflateSync} from 'node:zlib';
import {pause, serve, start_browser} from './browser.mjs';

const args = process.argv.slice(2);
const option = (name) => { const i = args.indexOf(name); return i < 0 ? null : args.splice(i, 2)[1]; };
const flag = (name) => { const i = args.indexOf(name); return i >= 0 && args.splice(i, 1).length > 0; };
const snapshot = option('--snapshot');
const pictures = option('--pictures');
const only = option('--only');
const browser_path = option('--browser');
const software = flag('--software');
const root = resolve(args[0] ?? 'build/web/web');
const PAGE = 'mapglobe_web_demo.js';
if (!existsSync(join(root, PAGE))) {
  console.error(`${root} has no ${PAGE}: build the web preset first`);
  process.exit(2);
}

const WIDTH = 1000, HEIGHT = 700, TIME = 1781000000;
const say = (ok, what) => { if (!ok) { throw new Error(what); } };
const same = (a, b, off = 1e-9) => Math.abs(a - b) <= off;
const state = async (page, which = 0) => JSON.parse(await page.run(
  `Module.ccall("demo_state", "string", ["number"], [${which}])`));
// The processor alone takes half a minute for a page with terrain, more beside others
const settle = (page) => page.until('Module.ccall("demo_busy", "number") === 0', 'the globe',
  software ? 120000 : 30000);

// ---- pictures: the options both programs take -------------------------------------------

// The shapes' picture and model are files that mapglobe_snapshot makes; without it the page
// shows the shapes without them. The heights are made up here (heights_tile).

// off: how many pixels, in percent, may differ by more than 32 of 255 (edges drawn a
// little otherwise; the fonts are each program's own)
const VIEWS = {
  far: {options: {lon: 16, lat: 64, height: 16000000}, flags: ['coastlines', 'stars'], off: 0.1},
  lit: {options: {lon: 16, lat: 40, height: 9000000}, flags: ['lit', 'stars'], off: 0.1},
  lit_near: {options: {lon: 8, lat: 46, height: 60000, tilt: 70, heading: 180}, flags: ['lit'], off: 0.05},
  tilted: {options: {lon: 10, lat: 60, height: 300000, tilt: 75}, flags: ['coastlines', 'graticule'], off: 0.05},
  objects: {options: {lon: 13.6, lat: 66.9, height: 30000, tilt: 60, heading: 30},
            flags: ['objects', 'coastlines'], off: 0.2},
  near: {options: {lon: 13.6, lat: 66.9, height: 1500, tilt: 82, heading: 30},
         flags: ['objects', 'coastlines', 'graticule'], off: 0.35},
  pole: {options: {lon: 0, lat: 89, height: 3000000}, flags: ['graticule', 'coastlines'], off: 0.05},
  shapes: {options: {lon: 14.75, lat: 67.98, height: 22000, heading: 35, tilt: 70}, flags: ['shapes'], off: 0.3},
  shapes_lit: {options: {lon: 15.1, lat: 67.7, height: 30000, tilt: 45}, flags: ['shapes', 'lit'], off: 0.3},
  models_lit: {options: {lon: 15.06, lat: 67.93, height: 3500, tilt: 71}, flags: ['shapes', 'lit'], off: 0.3},
  volumes: {options: {lon: 13.9, lat: 67.6, height: 12000, heading: 332, tilt: 75}, flags: ['volumes'], off: 0.3},
  terrain_lit: {options: {lon: 15, lat: 66.6, height: 9000, tilt: 70}, flags: ['terrain', 'lit'], off: 0.3},
  terrain_all: {options: {lon: 14.8, lat: 67.6, height: 16000, tilt: 65},
                flags: ['terrain', 'lit', 'shapes', 'volumes', 'coastlines'], off: 0.5},
  no_sky: {options: {lon: 100, lat: 0, height: 20000000}, flags: ['no-sky', 'stars'], off: 0.15},
};

const temporary = mkdtempSync(join(tmpdir(), 'mapglobe-web-'));

/// A Terrarium tile of made-up hills, up to 1200 m, the same function over every level
function heights_tile(path) {
  const m = path.match(/^\/heights\/(\d+)\/(\d+)\/(\d+)\.png$/);
  if (!m) {
    return null;
  }
  const [z, x, y] = m.slice(1).map(Number);
  const rows = Buffer.alloc(256 * (1 + 256 * 3));
  for (let j = 0; j < 256; ++j) {
    for (let i = 0; i < 256; ++i) {
      const u = (x + (i + 0.5) / 256) / 2 ** z * 2 * Math.PI, v = (y + (j + 0.5) / 256) / 2 ** z * 2 * Math.PI;
      const height = 32768 + 600 + 400 * Math.sin(900 * u) * Math.cos(700 * v) + 200 * Math.sin(2600 * u + 1900 * v);
      const at = j * 769 + 1 + 3 * i;
      rows[at] = height >> 8;
      rows[at + 1] = height & 255;
      rows[at + 2] = Math.floor((height % 1) * 256);
    }
  }
  const chunk = (type, data) => {
    const body = Buffer.concat([Buffer.from(type), data]);
    const out = Buffer.alloc(body.length + 8);
    out.writeUInt32BE(data.length, 0);
    body.copy(out, 4);
    out.writeUInt32BE(crc32(body), body.length + 4);
    return out;
  };
  const header = Buffer.from([0, 0, 1, 0, 0, 0, 1, 0, 8, 2, 0, 0, 0]); // 256 x 256, RGB
  return Buffer.concat([Buffer.from('89504e470d0a1a0a', 'hex'), chunk('IHDR', header),
    chunk('IDAT', deflateSync(rows, {level: 1})), chunk('IEND', Buffer.alloc(0))]);
}

const HEIGHTS = 'heights/{z}/{x}/{y}.png';

/// A folder for what mapglobe_snapshot writes beside its picture
const folder_of = (name) => {
  const folder = join(temporary, name);
  mkdirSync(folder, {recursive: true});
  return folder;
};

async function qt_picture(name, {options, flags}, address) {
  const folder = folder_of(name);
  const file = join(folder, 'picture.png');
  const more = [];
  if (flags.includes('terrain')) {
    const sources = JSON.parse(readFileSync(resolve(import.meta.dirname, '../../data/heights.json'), 'utf8'));
    Object.values(sources)[0].url_template = `${address}/${HEIGHTS}`;
    writeFileSync(join(folder, 'heights.json'), JSON.stringify(sources));
    more.push('--heights', folder);
  }
  await promisify(execFile)(resolve(snapshot), [file, '--size', `${WIDTH}x${HEIGHT}`, '--time', `${TIME}`,
    ...Object.entries(options).flatMap(([key, value]) => [`--${key}`, `${value}`]),
    ...flags.map((f) => `--${f}`), ...more],
  {env: {...process.env, QT_ENABLE_HIGHDPI_SCALING: '0', TEMP: folder, TMP: folder, TMPDIR: folder}});
  return readFileSync(file);
}

/// Two PNGs compared in the page: the share of pixels (percent) that differ by more than 32
const differ = (page, a, b) => page.run(`(async () => {
  const pixels = async (text) => {
    const image = await createImageBitmap(await (await fetch('data:image/png;base64,' + text)).blob());
    const context = new OffscreenCanvas(image.width, image.height).getContext('2d');
    context.drawImage(image, 0, 0);
    return context.getImageData(0, 0, image.width, image.height).data;
  };
  const [p, q] = [await pixels('${a.toString('base64')}'), await pixels('${b.toString('base64')}')];
  if (p.length !== q.length) { return 100; }
  let off = 0;
  for (let i = 0; i < p.length; i += 4) {
    off += Math.max(Math.abs(p[i] - q[i]), Math.abs(p[i + 1] - q[i + 1]), Math.abs(p[i + 2] - q[i + 2])) > 32;
  }
  return 400 * off / p.length;
})()`);

/// How many colours a picture has, up to 1000: an empty page has a few
const colours = (page, a) => page.run(`(async () => {
  const image = await createImageBitmap(await (await fetch('data:image/png;base64,${a.toString('base64')}')).blob());
  const context = new OffscreenCanvas(image.width, image.height).getContext('2d');
  context.drawImage(image, 0, 0);
  const seen = new Set(new Uint32Array(context.getImageData(0, 0, image.width, image.height).data.buffer));
  return Math.min(seen.size, 1000);
})()`);

const CHECKS = {};
for (const [name, view] of Object.entries(VIEWS)) {
  CHECKS[`picture ${name}`] = {
    query: `${new URLSearchParams({...view.options, time: TIME})}&${view.flags.join('&')}`,
    folder: folder_of(name),
    // Before the page, which shows the files it makes
    before: async (address) => {
      if (snapshot) {
        view.qt = await qt_picture(name, view, address);
      }
      return `&heights=${encodeURIComponent(`${address}/${HEIGHTS}`)}`
        + (snapshot && view.flags.includes('shapes') ? `&files=${encodeURIComponent(`${address}/files/`)}` : '');
    },
    async run(page) {
      const drawn = await page.picture();
      if (pictures) {
        writeFileSync(join(pictures, `${name}.png`), drawn);
      }
      say(await colours(page, drawn) > 100, 'the picture is empty');
      if (!snapshot) {
        return 'drawn';
      }
      const qt = view.qt;
      if (pictures) {
        writeFileSync(join(pictures, `${name}.qt.png`), qt);
      }
      const off = await differ(page, drawn, qt);
      say(off <= view.off, `${off.toFixed(4)} % of the pixels differ from Qt's`);
      return `${off.toFixed(4)} % of the pixels differ from Qt's`;
    },
  };
}

// ---- the mouse, the wheel, the keys, the size -------------------------------------------

const mouse = (page, type, x, y, more = {}) =>
  page.call('Input.dispatchMouseEvent', {type, x, y, button: 'none', ...more});
const drag = async (page, from, to, button = 'left') => {
  await mouse(page, 'mousePressed', ...from, {button, clickCount: 1});
  for (let k = 1; k <= 5; ++k) {
    await mouse(page, 'mouseMoved', from[0] + (to[0] - from[0]) * k / 5,
      from[1] + (to[1] - from[1]) * k / 5, {button});
    await pause(30);
  }
  await pause(200); // still at the end, so that nothing glides on
  await mouse(page, 'mouseReleased', ...to, {button, clickCount: 1});
  await pause(100);
};
const key = async (page, name, code, text) => {
  await page.call('Input.dispatchKeyEvent', {type: 'keyDown', key: name, code, text});
  await page.call('Input.dispatchKeyEvent', {type: 'keyUp', key: name, code});
};
/// Fingers from here to there, together
const fingers = async (page, from, to, steps = 10) => {
  const at = (s) => from.map(([x, y], id) => ({id, x: x + (to[id][0] - x) * s, y: y + (to[id][1] - y) * s}));
  await page.call('Input.dispatchTouchEvent', {type: 'touchStart', touchPoints: at(0)});
  for (let k = 1; k <= steps; ++k) {
    await page.call('Input.dispatchTouchEvent', {type: 'touchMove', touchPoints: at(k / steps)});
    await pause(20);
  }
  await pause(200); // still at the end, so that nothing glides on
  await page.call('Input.dispatchTouchEvent', {type: 'touchEnd', touchPoints: []});
  await pause(100);
};
const START = 'lon=10&lat=50&height=9000000';

Object.assign(CHECKS, {
  'no frames while nothing changes': {query: START, async run(page) {
    await pause(500);
    const before = await state(page);
    await pause(1000);
    const after = await state(page);
    say(after.frames === before.frames, `${after.frames - before.frames} frames in a second`);
    return `${after.frames} frames in all`;
  }},
  'a drag turns the globe, and goes on outside': {query: START, async run(page) {
    const before = await state(page);
    await drag(page, [500, 350], [300, 350]);
    const turned = await state(page);
    say(turned.lon > before.lon + 5, `lon ${before.lon} -> ${turned.lon}`);
    say(same(turned.height, before.height, 1), 'the height changed');
    await drag(page, [500, 350], [500, -50]); // past the window's top
    const up = await state(page);
    say(up.lat < turned.lat - 5, `lat ${turned.lat} -> ${up.lat}`);
    await drag(page, [500, 350], [500, 250], 'middle');
    const tilted = await state(page);
    say(!same(tilted.tilt, up.tilt, 1), 'the middle button did not tilt');
    await drag(page, [500, 350], [500, 250], 'right');
    const zoomed = await state(page);
    say(!same(zoomed.height / tilted.height, 1, 0.05), 'the right button did not zoom');
  }},
  'the wheel': {query: START, async run(page) {
    const before = await state(page);
    await mouse(page, 'mouseWheel', 500, 350, {deltaX: 0, deltaY: -100});
    await pause(1500);
    const nearer = await state(page);
    say(nearer.height < before.height * 0.95, `${before.height} -> ${nearer.height}`);
    await mouse(page, 'mouseWheel', 500, 350, {deltaX: 0, deltaY: 100});
    await pause(1500);
    const back = await state(page);
    say(same(back.height / before.height, 1, 0.02), `back at ${back.height}`);
  }},
  'a double click': {query: START, async run(page) {
    const before = await state(page);
    for (const clickCount of [1, 2]) {
      await mouse(page, 'mousePressed', 600, 300, {button: 'left', clickCount});
      await mouse(page, 'mouseReleased', 600, 300, {button: 'left', clickCount});
    }
    await pause(2000);
    const after = await state(page);
    say(after.height < before.height * 0.8, `${before.height} -> ${after.height}`);
  }},
  'the keys, once the globe has the focus': {query: START, async run(page) {
    const before = await state(page);
    await key(page, 'ArrowRight', 'ArrowRight');
    await pause(200);
    say(same((await state(page)).lon, before.lon), 'a key was taken without the focus');
    await mouse(page, 'mousePressed', 500, 350, {button: 'left', clickCount: 1});
    await mouse(page, 'mouseReleased', 500, 350, {button: 'left', clickCount: 1});
    await key(page, 'ArrowRight', 'ArrowRight');
    await pause(200);
    const right = await state(page);
    say(right.lon > before.lon + 1, `lon ${before.lon} -> ${right.lon}`);
    await key(page, '+', 'NumpadAdd', '+');
    await pause(1500);
    say((await state(page)).height < right.height * 0.95, 'Plus did not zoom');
  }},
  'fingers: one turns the globe, two zoom, turn and tilt it': {query: START, async run(page) {
    await page.call('Emulation.setTouchEmulationEnabled', {enabled: true, maxTouchPoints: 5});
    const before = await state(page);
    await fingers(page, [[500, 350]], [[300, 350]]);
    const turned = await state(page);
    say(turned.lon > before.lon + 5, `lon ${before.lon} -> ${turned.lon}`);
    await fingers(page, [[450, 350], [550, 350]], [[400, 350], [600, 350]]);
    const nearer = await state(page);
    say(same(nearer.height / turned.height, 0.5, 0.05), `height ${turned.height} -> ${nearer.height}`);
    await fingers(page, [[400, 350], [600, 350]], [[500, 250], [500, 450]]);
    const twisted = await state(page);
    say(Math.abs(twisted.heading - nearer.heading) > 20, `heading ${twisted.heading}`);
    await fingers(page, [[450, 450], [550, 450]], [[450, 350], [550, 350]]);
    const tilted = await state(page);
    say(tilted.tilt > twisted.tilt + 10, `tilt ${twisted.tilt} -> ${tilted.tilt}`);
    // Two taps, as a double click: a finger does not wait for a busy page's answers
    const answers = [];
    for (const type of ['touchStart', 'touchEnd', 'touchStart', 'touchEnd']) {
      const touchPoints = type === 'touchStart' ? [{id: 0, x: 500, y: 350}] : [];
      answers.push(page.call('Input.dispatchTouchEvent', {type, touchPoints}));
      await pause(40);
    }
    await Promise.all(answers);
    await page.until(`JSON.parse(Module.ccall("demo_state", "string")).height < ${tilted.height * 0.8}`,
      'two taps to zoom in', 10000);
  }},
  'one finger left to the page': {query: `${START}&one-finger`, async run(page) {
    await page.call('Emulation.setTouchEmulationEnabled', {enabled: true, maxTouchPoints: 5});
    // More page under the globe, to scroll to
    await page.run(`document.body.style.height = '3000px'; document.documentElement.style.height = 'auto';
      document.getElementById('globe').style.flex = '0 0 700px'; 1`);
    await pause(300);
    const before = await state(page);
    await fingers(page, [[500, 500]], [[500, 200]]);
    const after = await state(page);
    say(same(after.lat, before.lat) && same(after.lon, before.lon), 'one finger turned the globe');
    say(await page.run('scrollY') > 50, 'the page did not scroll');
    await page.run('scrollTo(0, 0)');
    await fingers(page, [[450, 350], [550, 350]], [[400, 350], [600, 350]]);
    say((await state(page)).height < before.height * 0.6, 'two fingers did not zoom');
  }},
  'another size, and a denser screen': {query: START, async run(page) {
    // A density that changes alone is told to a page by a real screen, not by this one
    for (const [width, height, deviceScaleFactor] of [[600, 500, 1], [700, 500, 2], [1200, 400, 1.5]]) {
      await page.call('Emulation.setDeviceMetricsOverride', {width, height, deviceScaleFactor, mobile: false});
      await page.until(`(() => { const c = document.getElementById('globe');
        return c.width === ${width * deviceScaleFactor} && c.height === ${height * deviceScaleFactor}; })()`,
      `${width} x ${height} at ${deviceScaleFactor}`);
      await settle(page);
      say(await colours(page, await page.picture()) > 100, 'the picture is empty');
    }
  }},
  'no more pixels than two to a CSS pixel, or as many as are asked for': {query: START, async run(page, asked, address) {
    const width = 'document.getElementById("globe").width';
    await page.call('Emulation.setDeviceMetricsOverride', {width: 400, height: 300, deviceScaleFactor: 3, mobile: false});
    await page.until(`${width} === 800`, 'two pixels to each');
    await page.call('Page.navigate', {url: `${address}/index.html?bare&${START}&max-ratio=0`});
    await page.until(`${width} === 1200`, 'all of the screen\'s pixels');
    await settle(page);
    // Wider than any browser draws: fewer pixels are given
    await page.run('document.getElementById("globe").style.cssText = "flex: none; width: 40000px; height: 60px"; 1');
    await page.until(`${width} > 40000`, 'the wide canvas');
    await settle(page);
    const buffer = await page.run('document.getElementById("globe").getContext("webgl2").drawingBufferWidth');
    say(buffer > 0 && buffer < 120000, `drawn ${buffer} pixels wide`);
  }},
  'a canvas with a border and padding, scaled by the page': {query: START, async run(page) {
    await page.run(`document.getElementById('globe').style.cssText =
      'flex: none; box-sizing: content-box; width: 600px; height: 400px; border: 10px solid red;'
      + 'padding: 30px 50px 0 90px; transform: scale(0.5); transform-origin: 0 0'; 1`);
    await page.until('document.getElementById("globe").width === 600', 'the new size');
    await settle(page);
    // The picture's middle, which shows the place under the camera
    await mouse(page, 'mouseMoved', (10 + 90 + 300) / 2, (10 + 30 + 200) / 2);
    await pause(300);
    const {lon, lat} = await state(page);
    const [, north, east] = (await page.run('Module.ccall("demo_status", "string")'))
      .match(/([\d.]+)° ?N\D+([\d.]+)° ?E/) ?? [];
    say(same(Number(north), lat, 0.2) && same(Number(east), lon, 0.2),
      `the mouse at ${north} N ${east} E, the camera at ${lat} N ${lon} E`);
  }},
  'out of sight nothing is drawn, and in sight again it is': {query: START, async run(page) {
    await page.run(`document.body.style.height = '5000px'; document.documentElement.style.height = 'auto';
      document.getElementById('globe').style.flex = '0 0 700px'; scrollTo(0, 3000); 1`);
    await pause(500);
    const before = (await state(page)).frames;
    await page.run('Module.ccall("demo_show", null, ["string", "number"], ["graticule", 1])');
    await pause(500);
    const hidden = (await state(page)).frames;
    say(hidden === before, `${hidden - before} frames out of sight`);
    await page.run('scrollTo(0, 0)');
    await page.until(`JSON.parse(Module.ccall("demo_state", "string")).frames > ${hidden}`, 'a frame in sight');
  }},
  'the graphics taken away and given back': {noisy: true,
    size: software ? {width: 400, height: 280} : undefined, // everything at once takes long there
    query: `lon=14.8&lat=67.6&height=16000&tilt=65&time=${TIME}&lit&terrain&shapes&volumes&objects&stars&coastlines&graticule&attribution`,
    before: async (address) => `&heights=${encodeURIComponent(`${address}/${HEIGHTS}`)}`,
    async run(page) {
      const before = await page.picture();
      const frames = (await state(page)).frames;
      await page.run(`window.lose = document.getElementById('globe').getContext('webgl2')
        .getExtension('WEBGL_lose_context'); lose.loseContext(); 1`);
      await pause(500);
      // Calls go on meanwhile
      for (const on of [0, 1]) {
        await page.run(`Module.ccall("demo_show", null, ["string", "number"], ["graticule", ${on}])`);
      }
      say((await state(page)).frames === frames, 'frames without graphics');
      await page.run('lose.restoreContext(); 1');
      await page.until(`JSON.parse(Module.ccall("demo_state", "string")).frames > ${frames}`, 'a frame after it');
      await settle(page);
      const off = await differ(page, before, await page.picture());
      say(off <= 0.05, `${off} % of the pixels differ`);
      const said = page.said.filter((text) => !/CONTEXT_LOST_WEBGL: loseContext|ReadPixels/.test(text));
      say(said.length === 0, `the console said: ${said.join('; ')}`);
    }},
  'three globes on a page, each its own': {query: `${START}&globes=3&graticule`, async run(page) {
    const all = () => Promise.all([0, 1, 2].map((k) => state(page, k)));
    const before = await all();
    await mouse(page, 'mousePressed', 500, 350, {button: 'left', clickCount: 1}); // on the second
    for (let x = 500; x >= 400; x -= 20) {
      await mouse(page, 'mouseMoved', x, 350, {button: 'left', buttons: 1});
    }
    await pause(200);
    await mouse(page, 'mouseReleased', 400, 350, {button: 'left', clickCount: 1});
    await pause(300);
    const after = await all();
    say(after[1].lon > before[1].lon + 5 || after[1].lon < before[1].lon - 5, 'the second did not turn');
    say([0, 2].every((k) => same(after[k].lon, before[k].lon)), 'another turned too');
    // One taken away and made again on its canvas, the others as they were
    await page.run('Module.ccall("demo_globe", null, ["number", "number"], [1, 0])');
    await key(page, 'Escape', 'Escape');
    await settle(page);
    await page.run('Module.ccall("demo_globe", null, ["number", "number"], [1, 1])');
    await settle(page);
    const again = await all();
    say(same(again[1].lon, before[1].lon) && same(again[0].lon, before[0].lon), 'not as first made');
    say(await colours(page, await page.picture()) > 100, 'the picture is empty');
  }},
  // ---- the globe's data ---------------------------------------------------------------
  'the data that is not there stops nothing': {query: `${START}&coastlines&stars`, refuse: true,
    noisy: true, async run(page, asked) {
      const error = await page.run('Module.ccall("demo_error", "string")');
      say(error.includes('ne_50m_coastline.bin') && error.includes('bsc5_stars.csv'), `said: "${error}"`);
      say(asked.some((path) => path.includes('/natural_earth/')), 'the finer tiles were not asked for');
      const picture = await page.picture();
      say(await colours(page, picture) > 100, 'no globe');
      return 'the globe with the base layer in the program';
    }},
  'only what is shown is fetched': {query: 'lon=10&lat=50&height=30000000', async run(page, asked) {
    const data = asked.filter((path) => path.startsWith('/data/') && !path.includes('/natural_earth/'));
    say(data.length === 0, `fetched ${data}`);
    say(!asked.some((path) => path.includes('/natural_earth/0/')), 'the level in the program was fetched');
  }},
});

// ---- all of them, each on a page and a server of its own ---------------------------------

if (pictures) {
  mkdirSync(pictures, {recursive: true});
}
const angle = {win32: 'd3d11', darwin: 'metal'}[process.platform];
const flags = software ? ['--use-angle=swiftshader', '--enable-unsafe-swiftshader']
  : angle ? [`--use-angle=${angle}`] : [];
const browser = await start_browser(browser_path, flags);
let failed = 0;
const wanted = Object.entries(CHECKS).filter(([name]) => !only || name.includes(only));
const line = async ([name, check]) => {
  const site = await serve(root, {refuse: (path) => check.refuse && path.startsWith('/data/'),
    folders: check.folder ? {'/files/': check.folder} : {}, make: heights_tile});
  const start = Date.now();
  let page = null;
  try {
    const more = check.before ? await check.before(site.address) : '';
    page = await browser.open(`${site.address}/index.html?bare&${check.query}${more}`,
      check.size ?? {width: WIDTH, height: HEIGHT});
    await page.until('typeof Module === "object" && !!Module.ccall', 'the program');
    await settle(page);
    const note = await check.run(page, site.asked, site.address);
    // The pictures taken here make the graphics wait, which it may say
    const said = page.said.filter((text) => !text.includes('GPU stall due to ReadPixels'));
    say(check.noisy || said.length === 0, `the console said: ${said.join('; ')}`);
    console.log(`ok      ${name}${note ? `: ${note}` : ''} (${Date.now() - start} ms)`);
  } catch (error) {
    failed += 1;
    console.log(`FAILED  ${name}: ${error.message}`);
  }
  await page?.close().catch(() => {});
  site.stop();
};
// Four at a time
const queue = [...wanted];
await Promise.all([1, 2, 3, 4].map(async () => {
  while (queue.length > 0) {
    await line(queue.shift());
  }
}));
await browser.stop();
rmSync(temporary, {recursive: true, force: true});
console.log(failed === 0 && wanted.length > 0 ? `all ${wanted.length} pass` : `${failed} of ${wanted.length} failed`);
process.exit(failed === 0 && wanted.length > 0 ? 0 : 1);
