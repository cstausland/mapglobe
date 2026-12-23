// A browser without a window, over the DevTools protocol, for tests/web/check.mjs: Chrome,
// Chromium or Edge, with a profile of its own, so that nothing of the user's is read or
// changed. Nothing to install: Node.js 22 or newer has the WebSocket it needs.

import {spawn} from 'node:child_process';
import {createReadStream, existsSync, mkdtempSync, rmSync, statSync} from 'node:fs';
import {createServer} from 'node:http';
import {tmpdir} from 'node:os';
import {join, normalize, sep} from 'node:path';

export const pause = (ms) => new Promise((done) => setTimeout(done, ms));

const TYPES = {html: 'text/html', js: 'text/javascript', wasm: 'application/wasm', jpg: 'image/jpeg',
  png: 'image/png'};

/// Serve a folder on this computer only. `asked` collects the paths asked for; `refuse` is
/// a test of a path answered with 404. `folders` are served too, by the path they are
/// under, and `make` may give the bytes of a path itself.
export async function serve(root, {asked = [], refuse = () => false, folders = {}, make = () => null} = {}) {
  const server = createServer((request, answer) => {
    const path = decodeURIComponent(new URL(request.url, 'http://x').pathname);
    const under = Object.keys(folders).find((prefix) => path.startsWith(prefix));
    const folder = under ? folders[under] : root;
    const file = join(folder, normalize(under ? path.slice(under.length - 1) : path));
    asked.push(path);
    const made = make(path);
    if (made) {
      answer.writeHead(200, {'content-type': TYPES[path.split('.').pop()] ?? 'application/octet-stream'});
      answer.end(made);
      return;
    }
    if (!file.startsWith(folder + sep) || refuse(path) || !existsSync(file) || !statSync(file).isFile()) {
      answer.writeHead(404).end();
      return;
    }
    answer.writeHead(200, {'content-type': TYPES[file.split('.').pop()] ?? 'application/octet-stream',
      'cache-control': 'no-store'});
    createReadStream(file).pipe(answer);
  });
  await new Promise((ready) => server.listen(0, '127.0.0.1', ready));
  return {address: `http://127.0.0.1:${server.address().port}`, asked, stop: () => {
    server.closeAllConnections();
    server.close();
  }};
}

function find_browser(given) {
  return [given, 'C:/Program Files/Google/Chrome/Application/chrome.exe',
    'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe', '/usr/bin/google-chrome',
    '/usr/bin/chromium', '/usr/bin/chromium-browser',
    '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome'].find((p) => p && existsSync(p));
}

export async function start_browser(given, flags = []) {
  const program_path = find_browser(given);
  if (!program_path) {
    throw new Error('no Chrome, Chromium or Edge found: name one with --browser');
  }
  const profile = mkdtempSync(join(tmpdir(), 'mapglobe-browser-'));
  const program = spawn(program_path, ['--headless=new', '--remote-debugging-port=0',
    `--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check',
    '--disable-background-timer-throttling', '--disable-renderer-backgrounding',
    '--disable-backgrounding-occluded-windows',
    '--edge-skip-compat-layer-relaunch', // Edge would start another of itself, and end
    ...flags, 'about:blank'],
  {stdio: ['ignore', 'ignore', 'pipe']});
  const address = await new Promise((found, failed) => {
    let said = '';
    const late = setTimeout(() => failed(new Error(`the browser did not start: ${said}`)), 30000);
    program.stderr.on('data', (data) => {
      said += data;
      const m = said.match(/ws:\/\/\S+/);
      if (m) {
        clearTimeout(late);
        found(m[0]);
      }
    });
    program.on('exit', (code) => failed(new Error(`the browser stopped, code ${code}`)));
  });
  const socket = new WebSocket(address);
  await new Promise((open, failed) => { socket.onopen = open; socket.onerror = failed; });
  const waiting = new Map();
  const listeners = new Set();
  let last = 0;
  socket.onmessage = ({data}) => {
    const message = JSON.parse(data);
    if (!message.id) {
      listeners.forEach((listener) => listener(message));
      return;
    }
    const {done, failed} = waiting.get(message.id);
    waiting.delete(message.id);
    message.error ? failed(new Error(message.error.message)) : done(message.result);
  };
  const send = (method, params = {}, sessionId) => new Promise((done, failed) => {
    const id = ++last;
    waiting.set(id, {done, failed});
    socket.send(JSON.stringify({id, method, params, sessionId}));
  });
  const stop = async () => {
    const gone = new Promise((done) => program.on('exit', done));
    send('Browser.close').catch(() => {});
    if (await Promise.race([gone.then(() => true), pause(10000)]) !== true) {
      program.kill();
      await gone;
    }
    rmSync(profile, {recursive: true, force: true, maxRetries: 10, retryDelay: 200});
  };
  /// A page of its own, `said` its console's warnings and errors.
  const open = async (url, {width = 1000, height = 700, ratio = 1} = {}) => {
    // A window of its own: a page behind another would draw no frames
    const {targetId} = await send('Target.createTarget', {url: 'about:blank', newWindow: true});
    const {sessionId} = await send('Target.attachToTarget', {targetId, flatten: true});
    const page = {said: [], call: (method, params) => send(method, params, sessionId)};
    const listener = ({method, params, sessionId: from}) => {
      if (from !== sessionId) {
        return;
      }
      if (method === 'Runtime.consoleAPICalled' && ['error', 'warning'].includes(params.type)) {
        page.said.push(params.args.map((a) => a.value ?? a.description).join(' '));
      } else if (method === 'Runtime.exceptionThrown') {
        const e = params.exceptionDetails;
        page.said.push(e.exception?.description ?? e.text);
      } else if (method === 'Log.entryAdded' && ['error', 'warning'].includes(params.entry.level)) {
        page.said.push(params.entry.text); // WebGL's own complaints, among others
      }
    };
    listeners.add(listener);
    await page.call('Runtime.enable');
    await page.call('Log.enable');
    await page.call('Emulation.setDeviceMetricsOverride',
      {width, height, deviceScaleFactor: ratio, mobile: false});
    await page.call('Page.navigate', {url});
    page.run = async (expression) => {
      const answer = await page.call('Runtime.evaluate',
        {expression, awaitPromise: true, returnByValue: true});
      if (answer.exceptionDetails) {
        throw new Error(answer.exceptionDetails.exception?.description ?? 'the page threw');
      }
      return answer.result.value;
    };
    page.until = async (expression, what, limit_ms = 30000) => {
      const end = Date.now() + limit_ms;
      while (!await page.run(expression).catch(() => false)) {
        if (Date.now() > end) {
          throw new Error(`waited in vain for ${what}: ${page.said.join('; ')}`);
        }
        await pause(50);
      }
    };
    page.picture = async () =>
      Buffer.from((await page.call('Page.captureScreenshot', {format: 'png'})).data, 'base64');
    page.close = async () => {
      listeners.delete(listener);
      await send('Target.closeTarget', {targetId});
    };
    return page;
  };
  return {open, stop, path: program_path};
}

/// What the browser draws with: the GPU, or the CPU (software)
export function graphics_flags(software) {
  const angle = {win32: 'd3d11', darwin: 'metal'}[process.platform];
  return software ? ['--use-angle=swiftshader', '--enable-unsafe-swiftshader']
    : angle ? [`--use-angle=${angle}`] : [];
}

/// Two PNGs compared in the page: the share of pixels (percent) that differ by more than 32
export const differ = (page, a, b) => page.run(`(async () => {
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
export const colours = (page, a) => page.run(`(async () => {
  const image = await createImageBitmap(await (await fetch('data:image/png;base64,${a.toString('base64')}')).blob());
  const context = new OffscreenCanvas(image.width, image.height).getContext('2d');
  context.drawImage(image, 0, 0);
  const seen = new Set(new Uint32Array(context.getImageData(0, 0, image.width, image.height).data.buffer));
  return Math.min(seen.size, 1000);
})()`);

export const mouse = (page, type, x, y, more = {}) =>
  page.call('Input.dispatchMouseEvent', {type, x, y, button: 'none', ...more});
export const drag = async (page, from, to, button = 'left') => {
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
