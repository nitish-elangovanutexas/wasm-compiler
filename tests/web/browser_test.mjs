// Drives the built playground in a real browser (headless Chrome, over the
// DevTools protocol; no packages needed) and compares what the page shows with
// what the native compiler's interpreter prints.
//
//   node browser_test.mjs --site build-web/site --wcc build/wcc
//                         [--chrome google-chrome] [--screenshots DIR]
//
// With --url the deployed page at that address is tested instead of a local
// server, and --site names the source folder `web`, for the examples it has.
import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { extname, join, normalize, resolve } from 'node:path';

const options = { chrome: 'google-chrome', screenshots: null };
for (let i = 2; i + 1 < process.argv.length; i += 2) {
  options[process.argv[i].slice(2)] = process.argv[i + 1];
}
const site = resolve(options.site);
const wcc = resolve(options.wcc);
const scratch = mkdtempSync(join(tmpdir(), 'wc-browser-'));

// ---- A static file server ----

const TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json',
  '.wasm': 'application/wasm',
  '.svg': 'image/svg+xml',
  '.wc': 'text/plain; charset=utf-8',
};

const server = createServer((request, response) => {
  // Served from a subdirectory, as GitHub Pages does.
  let path = decodeURIComponent(new URL(request.url, 'http://x').pathname);
  path = path.replace(/^\/wasm-compiler\//, '/');
  if (path === '/') path = '/index.html';
  const file = join(site, normalize(path));
  if (!file.startsWith(site) || !existsSync(file)) {
    response.writeHead(404).end();
    return;
  }
  response.writeHead(200, { 'content-type': TYPES[extname(file)] || 'application/octet-stream' });
  response.end(readFileSync(file));
});
await new Promise((done) => server.listen(0, '127.0.0.1', done));
const base = options.url ?? `http://127.0.0.1:${server.address().port}/wasm-compiler/`;

// ---- The browser ----

const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
const profile = join(scratch, 'profile');
const chrome = spawn(options.chrome, [
  '--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
  '--no-first-run', '--no-default-browser-check', '--hide-scrollbars',
  'about:blank',
], { stdio: 'ignore' });

async function debuggerUrl() {
  const portFile = join(profile, 'DevToolsActivePort');
  for (let i = 0; i < 200; ++i) {
    if (existsSync(portFile)) {
      const port = readFileSync(portFile, 'utf8').split('\n')[0];
      const targets = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
      const page = targets.find((t) => t.type === 'page');
      if (page) return page.webSocketDebuggerUrl;
    }
    await sleep(100);
  }
  throw new Error('the browser did not start');
}

const socket = new WebSocket(await debuggerUrl());
await new Promise((done, fail) => {
  socket.onopen = done;
  socket.onerror = fail;
});

let nextId = 0;
const replies = new Map();
const pageErrors = [];
socket.onmessage = ({ data }) => {
  const message = JSON.parse(data);
  if (message.id !== undefined) {
    replies.get(message.id)(message);
    replies.delete(message.id);
  } else if (message.method === 'Runtime.exceptionThrown') {
    pageErrors.push(message.params.exceptionDetails.exception?.description ??
                    message.params.exceptionDetails.text);
  } else if (message.method === 'Log.entryAdded' &&
             message.params.entry.level === 'error') {
    pageErrors.push(`${message.params.entry.text} ${message.params.entry.url ?? ''}`);
  }
};

function command(method, params = {}) {
  const id = ++nextId;
  socket.send(JSON.stringify({ id, method, params }));
  return new Promise((done, fail) => {
    replies.set(id, (m) => (m.error ? fail(new Error(m.error.message)) : done(m.result)));
  });
}

async function evaluate(expression) {
  const result = await command('Runtime.evaluate', {
    expression, returnByValue: true, awaitPromise: true,
  });
  if (result.exceptionDetails) {
    throw new Error(`${expression}: ${result.exceptionDetails.exception?.description}`);
  }
  return result.result.value;
}

async function until(expression, what, seconds = 60) {
  const end = Date.now() + seconds * 1000;
  while (Date.now() < end) {
    if (await evaluate(expression)) return;
    await sleep(50);
  }
  const status = await evaluate(`document.getElementById('status')?.textContent`);
  throw new Error(`timed out waiting for ${what} (status: ${status})`);
}

// ---- Page actions ----

const js = JSON.stringify;
const click = (selector) => evaluate(`document.querySelector(${js(selector)}).click()`);
const textOf = (selector) => evaluate(`document.querySelector(${js(selector)}).textContent`);

async function setSource(text) {
  await evaluate(`(() => {
    const source = document.getElementById('source');
    source.value = ${js(text)};
    source.dispatchEvent(new Event('input'));
  })()`);
}

async function chooseExample(file) {
  const text = readFileSync(join(site, 'examples', file), 'utf8');
  await evaluate(`(() => {
    const list = document.getElementById('examples');
    list.value = ${js(file)};
    list.dispatchEvent(new Event('change'));
  })()`);
  // Set once the page has put the example in the editor: not before, even when
  // it was already there, or the load could end a run started meanwhile.
  await until(`document.body.dataset.example === ${js(file)}`, file);
  return text;
}

// Presses Run, waits for the end, and returns the output pane.
async function runToEnd(seconds = 120) {
  await click('#run');
  await until(`document.body.dataset.state === 'ready'`, 'the program to end', seconds);
  return evaluate(`(() => {
    const spans = [...document.querySelectorAll('#view > span')];
    return {
      text: spans.filter((s) => s.className !== 'note' && s.textContent !== '')
                 .map((s) => s.textContent + '\\n').join(''),
      interpreted: spans.some((s) => s.textContent.includes('in the interpreter')),
      status: document.getElementById('status').textContent,
    };
  })()`);
}

// What `wcc --run` prints: standard output, then the trap line.
function expected(source) {
  const file = join(scratch, 'program.wc');
  writeFileSync(file, source);
  const result = spawnSync(wcc, ['--run', file], { encoding: 'utf8', maxBuffer: 1 << 26 });
  return result.stdout + result.stderr;
}

let failures = 0;
let checks = 0;
function check(condition, what, detail = '') {
  ++checks;
  if (condition) return;
  ++failures;
  console.log(`FAIL ${what}${detail ? `: ${detail}` : ''}`);
}

async function screenshot(name, scheme) {
  if (!options.screenshots) return;
  mkdirSync(options.screenshots, { recursive: true });
  await command('Emulation.setEmulatedMedia', {
    features: [{ name: 'prefers-color-scheme', value: scheme }],
  });
  await sleep(200);
  const { data } = await command('Page.captureScreenshot', { format: 'png' });
  writeFileSync(join(options.screenshots, `${name}.png`), Buffer.from(data, 'base64'));
}

// ---- The tests ----

// Deep recursion with large frames: more stack than Chrome gives a worker, so
// the page must give the same result from the interpreter. The divisions, which
// could trap, have to happen before the call, keeping 300 values alive over it.
function deepProgram() {
  const names = Array.from({ length: 300 }, (_, i) => `v${i}`);
  return `fn down(n: int) -> int {
    if (n == 0) { return 0; }
${names.map((v, i) => `    var ${v} = (n * ${i + 3}) / (n + ${i + 1});`).join('\n')}
    var below = down(n - 1);
${names.map((v) => `    below = below + ${v};`).join('\n')}
    return below;
}
fn main() { print(down(4998)); }
`;
}

try {
  await command('Runtime.enable');
  await command('Log.enable');
  await command('Page.enable');
  await command('Emulation.setDeviceMetricsOverride', {
    width: 1360, height: 820, deviceScaleFactor: 1, mobile: false,
  });
  await command('Page.navigate', { url: base });
  await until(`document.body?.dataset.state === 'ready' &&
               document.body.dataset.example !== undefined`, 'the page to load');

  const examples = JSON.parse(readFileSync(join(site, 'examples', 'index.json'), 'utf8'));
  for (const { file, expect } of examples) {
    const source = await chooseExample(file);
    if (expect === 'ok' || expect === 'trap') {
      const got = await runToEnd();
      const want = expected(source);
      check(got.text === want, `${file} output`, `got ${js(got.text.slice(0, 200))}`);
      check(/trap/.test(got.status) === (expect === 'trap'), `${file} status`, got.status);
      console.log(`${file}: ${got.status}${got.interpreted ? ' (interpreter)' : ''}`);
    } else if (expect === 'error') {
      await until(`document.querySelectorAll('#diagnostics li').length > 0`, 'diagnostics');
      const list = await textOf('#diagnostics');
      for (const code of ['E0401', 'E0501']) {
        check(list.includes(code), `${file} reports ${code}`, list);
      }
      check(await evaluate(`document.querySelectorAll('.squiggle').length > 0`),
            `${file} underlines the errors`);
      await screenshot('diagnostics', 'light');
    } else {
      await click('#run');
      await until(`document.querySelector('#view').textContent.includes('00000000')`,
                  'the endless loop to print');
      check(await evaluate(`document.body.dataset.state === 'running'`), 'it keeps running');
      // Editing still works while it runs.
      await click('[data-view="tokens"]');
      check((await textOf('#view')).includes('while'), 'tokens show while running');
      await click('#stop');
      check(await textOf('#status') === 'Stopped', 'Stop stops it');
      await click('[data-view="output"]');
    }
  }

  await setSource(deepProgram());
  const deep = await runToEnd();
  check(deep.text === expected(deepProgram()), 'deep recursion', js(deep.text));
  check(deep.interpreted, 'deep recursion falls back to the interpreter', deep.status);
  console.log(`deep recursion: ${deep.status}${deep.interpreted ? ' (interpreter)' : ''}`);

  // Every view, on the optimizer example.
  await chooseExample('optimizer.wc');
  const out = await runToEnd();
  check(out.text === '24\n140\n', 'optimizer output', js(out.text));
  await click('[data-view="ir"]');
  await until(`document.querySelectorAll('#stage-list button').length > 1`, 'IR stages');
  const stages = await evaluate(
      `[...document.querySelectorAll('#stage-list button')].map((b) => b.firstChild.textContent)`);
  for (const pass of ['lowering', 'inline', 'promote', 'bce', 'frames', 'dce']) {
    check(stages.includes(pass), `the IR view has the ${pass} stage`, stages.join(' '));
  }
  check((await textOf('#view')).includes('function @main'), 'IR is shown');
  await evaluate(`[...document.querySelectorAll('#stage-list button')]
      .find((b) => b.firstChild.textContent === 'bce').click()`);
  check((await textOf('#view')).includes('in-bounds'), 'bounds checks are proved');
  check(await evaluate(`document.querySelectorAll('#view .added').length > 0`),
        'the change made by a pass is highlighted');
  await screenshot('ir', 'light');
  await screenshot('ir-dark', 'dark');
  await click('[data-view="wat"]');
  check((await textOf('#view')).startsWith('(module'), 'Wasm text is shown');
  await click('[data-view="ast"]');
  check((await textOf('#view')).length > 100, 'the AST is shown');

  // Turning the passes off.
  await click('[data-view="ir"]');
  await evaluate(`document.querySelectorAll('#passes input').forEach((b) => b.click())`);
  await until(`document.querySelectorAll('#stage-list button').length === 1`,
              'only the lowering stage');
  const unoptimized = await runToEnd();
  check(unoptimized.text === '24\n140\n', 'output without passes', js(unoptimized.text));

  await evaluate(`document.querySelectorAll('#passes input').forEach((b) => b.click())`);
  await chooseExample('life.wc');
  await click('[data-view="output"]');
  await runToEnd();
  await screenshot('playground', 'light');

  // A narrow window must not overflow sideways.
  await command('Emulation.setDeviceMetricsOverride', {
    width: 390, height: 800, deviceScaleFactor: 1, mobile: true,
  });
  await sleep(200);
  check(await evaluate(`document.documentElement.scrollWidth <= 390`), 'fits a phone',
        String(await evaluate(`document.documentElement.scrollWidth`)));
  await screenshot('phone', 'light');

  check(pageErrors.length === 0, 'no errors in the page', pageErrors.join('; '));
} catch (error) {
  ++failures;
  console.log(`FAIL ${error.stack}`);
  if (pageErrors.length) console.log(pageErrors.join('\n'));
} finally {
  socket.close();
  chrome.kill();
  server.close();
  await sleep(500);
  rmSync(scratch, { recursive: true, force: true, maxRetries: 3 });
}
console.log(`${checks} checks, ${failures} failures`);
process.exit(failures ? 1 : 0);
