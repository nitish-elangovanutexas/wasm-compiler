// Compiles and runs programs off the page's thread, so that the page stays
// responsive and a program that never ends can be stopped by ending the worker.
import createCompiler from './compiler.js';
import { run } from './runtime.js';

const BATCH_BYTES = 16 * 1024;
const BATCH_MS = 50;
// The page shows no more than this; a program may print without end.
const MAX_OUTPUT = 1 << 20;

let pending = '';
let sent = 0;
let lastSend = 0;
let cut = false;

function flush() {
  if (pending) postMessage({ type: 'output', text: pending });
  pending = '';
  lastSend = performance.now();
}

function write(text) {
  if (cut) return;
  sent += text.length;
  pending += text;
  if (sent > MAX_OUTPUT) {
    cut = true;
    pending += '… output cut short; the program is still running.\n';
    flush();
  } else if (pending.length > BATCH_BYTES ||
             performance.now() - lastSend > BATCH_MS) {
    flush();
  }
}

const compiler = createCompiler({ onOutput: write });

function compile(module, source, passes) {
  const json = module.ccall('wc_compile', 'string', ['string', 'string'],
                            [source, passes]);
  const result = JSON.parse(json);
  if (result.ok) {
    const at = module.ccall('wc_module', 'number', [], []);
    const size = module.ccall('wc_module_size', 'number', [], []);
    // Copied: the compiler's memory moves and is reused.
    result.module = module.HEAPU8.slice(at, at + size);
  }
  return result;
}

function execute(module, source, bytes) {
  pending = '';
  sent = 0;
  cut = false;
  lastSend = performance.now();
  const started = performance.now();
  let result = run(bytes, write);
  let interpreted = false;
  if (result.status === 'host-stack') {
    // The browser's stack is smaller than the language's recursion limit needs
    // for this program. The interpreter does not use it: start again there.
    interpreted = true;
    flush();
    postMessage({ type: 'restart' });
    pending = '';
    sent = 0;
    cut = false;
    const trap = module.ccall('wc_interpret', 'string', ['string'], [source]);
    result = trap ? { status: 'trap', message: trap } : { status: 'ok' };
  }
  flush();
  postMessage({
    type: 'done',
    status: result.status,
    message: result.message || '',
    interpreted,
    ms: performance.now() - started,
  });
}

onmessage = async ({ data }) => {
  try {
    const module = await compiler;
    if (data.type === 'compile') {
      const result = compile(module, data.source, data.passes);
      postMessage({ type: 'compiled', id: data.id, result });
    } else if (data.type === 'run') {
      execute(module, data.source, data.module);
    }
  } catch (error) {
    // A bug in the compiler. The page replaces this worker.
    postMessage({ type: 'crashed', id: data.id, message: String(error) });
  }
};

compiler.then(() => postMessage({ type: 'ready' }),
              (error) => postMessage({ type: 'crashed', message: String(error) }));
