// Runs compiled modules under Node, behaving like a native program: printed
// text on stdout, a trap line on stderr and exit status 101.
//
//   node wasm_host.mjs [--time] FILE.wasm
//   node wasm_host.mjs --serve
//
// --time adds a last line to stderr, "main-ms N": how long compiling,
// instantiating and running the module took, without the start of Node.
//
// --serve reads one path per line and answers each with a line
// "STATUS OUTBYTES ERRBYTES" followed by those bytes, so that differential
// testing does not start a process per program.
//
// Programs run on a worker thread with a large stack: the language allows 5000
// active calls, more than Node's default stack holds for large frames.
import { readFileSync, writeSync } from 'node:fs';
import { createInterface } from 'node:readline';
import {
  Worker, isMainThread, parentPort,
} from 'node:worker_threads';

import { run, TRAP_STATUS } from '../web/runtime.js';

const HOST_ERROR = 3;
const STACK_MB = 256;

function execute(path) {
  let out = '';
  try {
    const bytes = readFileSync(path);
    const start = performance.now();
    const result = run(bytes, (line) => {
      out += line;
    });
    const ms = performance.now() - start;
    if (result.status === 'ok') return { status: 0, out, err: '', ms };
    if (result.status === 'trap') {
      return { status: TRAP_STATUS, out, err: result.message };
    }
    return { status: HOST_ERROR, out, err: 'host stack overflow\n' };
  } catch (error) {
    return { status: HOST_ERROR, out, err: `${error}\n` };
  }
}

function writeAll(fd, buffer) {
  let done = 0;
  while (done < buffer.length) {
    try {
      done += writeSync(fd, buffer, done);
    } catch (error) {
      if (error.code !== 'EAGAIN') throw error;
    }
  }
}

function startWorker() {
  return new Worker(new URL(import.meta.url), {
    resourceLimits: { stackSizeMb: STACK_MB },
  });
}

if (!isMainThread) {
  parentPort.on('message', (path) => parentPort.postMessage(execute(path)));
} else if (process.argv[2] === '--serve') {
  const worker = startWorker();
  const lines = createInterface({ input: process.stdin });
  worker.on('message', ({ status, out, err }) => {
    const o = Buffer.from(out);
    const e = Buffer.from(err);
    writeAll(1, Buffer.concat(
        [Buffer.from(`${status} ${o.length} ${e.length}\n`), o, e]));
  });
  lines.on('line', (path) => worker.postMessage(path));
  lines.on('close', () => worker.terminate());
} else {
  const timed = process.argv[2] === '--time';
  const files = process.argv.slice(timed ? 3 : 2);
  if (files.length !== 1) {
    process.stderr.write('usage: node wasm_host.mjs [--time] FILE.wasm | --serve\n');
    process.exit(2);
  }
  const worker = startWorker();
  worker.on('message', ({ status, out, err, ms }) => {
    writeAll(1, Buffer.from(out));
    writeAll(2, Buffer.from(err));
    if (timed && ms !== undefined) writeAll(2, Buffer.from(`main-ms ${ms}\n`));
    process.exitCode = status;
    worker.terminate();
  });
  worker.postMessage(files[0]);
}
