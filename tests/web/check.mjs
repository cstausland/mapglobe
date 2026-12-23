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
const state = async (page) => JSON.parse(await page.run('Module.ccall("demo_state", "string")'));
const settle = (page) => page.until('Module.ccall("demo_busy", "number") === 0', 'the globe');

// ---- pictures: the options both programs take -------------------------------------------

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
  no_sky: {options: {lon: 100, lat: 0, height: 20000000}, flags: ['no-sky', 'stars'], off: 0.15},
};

const temporary = mkdtempSync(join(tmpdir(), 'mapglobe-web-'));

async function qt_picture(name, {options, flags}) {
  const file = join(temporary, `${name}.png`);
  await promisify(execFile)(resolve(snapshot), [file, '--size', `${WIDTH}x${HEIGHT}`, '--time', `${TIME}`,
    ...Object.entries(options).flatMap(([key, value]) => [`--${key}`, `${value}`]),
    ...flags.map((f) => `--${f}`)], {env: {...process.env, QT_ENABLE_HIGHDPI_SCALING: '0'}});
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
    async run(page) {
      const drawn = await page.picture();
      if (pictures) {
        writeFileSync(join(pictures, `${name}.png`), drawn);
      }
      say(await colours(page, drawn) > 100, 'the picture is empty');
      if (!snapshot) {
        return 'drawn';
      }
      const qt = await qt_picture(name, view);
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
  const site = await serve(root, {refuse: (path) => check.refuse && path.startsWith('/data/')});
  const start = Date.now();
  let page = null;
  try {
    page = await browser.open(`${site.address}/index.html?bare&${check.query}`, {width: WIDTH, height: HEIGHT});
    await page.until('typeof Module === "object" && !!Module.ccall', 'the program');
    await settle(page);
    const note = await check.run(page, site.asked);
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
