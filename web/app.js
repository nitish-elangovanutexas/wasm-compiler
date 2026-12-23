import { diffLines } from './diff.js';

const PASSES = ['inline', 'promote', 'constfold', 'cse', 'licm', 'bce', 'frames', 'dce'];
const MAX_OUTPUT_LINES = 5000;
const MAX_HIGHLIGHT = 200000;

const $ = (id) => document.getElementById(id);
const source = $('source');
const view = $('view');

const state = {
  view: 'output',
  stage: null,      // Id of the IR stage shown; null is the last one.
  result: null,     // Of the newest finished compile.
  output: [],       // [{text, kind}]
  outputLines: 0,
  running: false,
};

// ---- Workers ----

// One worker compiles as you type; another runs the program, so that a program
// that never ends does not hold up the editor and can be stopped.
function startWorker(onMessage) {
  const worker = new Worker('compiler-worker.js', { type: 'module' });
  worker.onmessage = ({ data }) => onMessage(data);
  worker.onerror = () => onMessage({
    type: 'crashed', message: 'the compiler failed to load',
  });
  return worker;
}

let compiler;
let runner;
let requestId = 0;
const requests = new Map();

function startCompiler() {
  compiler = startWorker((data) => {
    if (data.type === 'compiled') {
      requests.get(data.id)?.resolve(data.result);
      requests.delete(data.id);
    } else if (data.type === 'ready') {
      $('run').disabled = state.running;
      if (!state.running) setStatus('Ready');
      document.body.dataset.state = 'ready';
    } else if (data.type === 'crashed') {
      for (const r of requests.values()) r.reject(new Error(data.message));
      requests.clear();
      compiler.terminate();
      setStatus(`Compiler error: ${data.message}`, true);
      if (data.id !== undefined) startCompiler();
    }
  });
}

function startRunner() {
  runner = startWorker(onRunMessage);
}

function compile() {
  const id = ++requestId;
  const passes = PASSES.filter((p) => $(`pass-${p}`).checked).join(',') || 'none';
  return new Promise((resolve, reject) => {
    requests.set(id, { resolve, reject });
    compiler.postMessage({ type: 'compile', id, source: source.value, passes });
  }).then((result) => {
    // A newer request makes this one stale.
    if (id === requestId) {
      state.result = result;
      showDiagnostics();
      highlight();
      if (!state.running) {
        const errors = result.diagnostics.length;
        setStatus(errors ? `${errors} compile error${errors > 1 ? 's' : ''}` : 'Ready', errors > 0);
      }
      if (state.view !== 'output') render();
    }
    return result;
  });
}

let timer;
function compileSoon() {
  clearTimeout(timer);
  timer = setTimeout(() => compile().catch(() => {}), 250);
}

// ---- Running ----

// Adds what the program printed (no kind), or a trap or remark of ours, which
// is shown however much was printed.
function append(text, kind = '') {
  const lines = text.split('\n');
  if (lines.at(-1) === '') lines.pop();
  if (kind) {
    state.output.push({ text: lines.join('\n'), kind });
  } else {
    const room = MAX_OUTPUT_LINES - state.outputLines;
    if (room < 0) return;
    state.outputLines += lines.length;
    state.output.push({ text: lines.slice(0, room).join('\n'), kind });
    if (lines.length > room) {
      state.output.push({
        text: `… only the first ${MAX_OUTPUT_LINES} lines are shown.`,
        kind: 'note',
      });
    }
  }
  if (state.view !== 'output') return;
  view.querySelector('.hint')?.remove();
  const atBottom = view.scrollHeight - view.scrollTop - view.clientHeight < 40;
  for (const c of state.output.slice(view.childElementCount)) {
    view.append(element('span', c.text, c.kind));
  }
  if (atBottom) view.scrollTop = view.scrollHeight;
}

function clearOutput() {
  state.output = [];
  state.outputLines = 0;
  if (state.view === 'output') render();
}

function setRunning(running) {
  state.running = running;
  $('run').disabled = running;
  $('stop').disabled = !running;
  document.body.dataset.state = running ? 'running' : 'ready';
}

function onRunMessage(data) {
  if (data.type === 'output') {
    append(data.text);
  } else if (data.type === 'restart') {
    clearOutput();
    append('This program recurses deeper than the browser’s WebAssembly stack allows; ' +
           'running it in the interpreter instead.', 'note');
  } else if (data.type === 'done') {
    setRunning(false);
    const time = data.ms < 10 ? data.ms.toFixed(1) : Math.round(data.ms);
    const how = data.interpreted ? ' in the interpreter' : '';
    if (data.status === 'trap') {
      append(data.message, 'trap');
      setStatus(`Stopped by a trap after ${time} ms${how}`, true);
    } else {
      setStatus(`Finished in ${time} ms${how}`);
    }
  } else if (data.type === 'crashed') {
    setRunning(false);
    append(data.message, 'trap');
    setStatus('The run failed', true);
    runner.terminate();
    startRunner();
  }
}

async function runProgram() {
  if (state.running || $('run').disabled) return;
  clearTimeout(timer);
  setRunning(true);
  setStatus('Compiling…');
  select('output');
  clearOutput();
  let result;
  try {
    result = await compile();
  } catch {
    setRunning(false);
    return;
  }
  if (!state.running) return; // Stopped while compiling.
  if (!result.ok) {
    setRunning(false);
    append(result.rendered || `compiler error: ${result.error}`, 'trap');
    setStatus('Not run: the program does not compile', true);
    return;
  }
  setStatus('Running…');
  runner.postMessage({ type: 'run', source: source.value, module: result.module });
}

function stopProgram() {
  if (!state.running) return;
  runner.terminate();
  startRunner();
  setRunning(false);
  append('Stopped.', 'note');
  setStatus('Stopped');
}

function setStatus(text, bad = false) {
  $('status').textContent = text;
  $('status').classList.toggle('bad', bad);
}

// ---- Views ----

function element(tag, text, className = '') {
  const node = document.createElement(tag);
  node.textContent = text;
  if (className) node.className = className;
  return node;
}

function select(name) {
  if (state.view === name) return;
  state.view = name;
  for (const tab of $('tabs').children) {
    tab.setAttribute('aria-selected', String(tab.dataset.view === name));
  }
  render();
}

function render() {
  const result = state.result;
  $('stages').hidden = state.view !== 'ir' || !result?.stages.length;
  view.replaceChildren();
  if (state.view === 'output') {
    for (const c of state.output) view.append(element('span', c.text, c.kind));
    if (!state.output.length && !state.running) {
      view.append(element('span', 'Press Run (Ctrl+Enter) to see what the program prints.', 'note hint'));
    }
    return;
  }
  if (!result) return;
  if (state.view === 'ir') return renderIr(result);
  const text = result[state.view];
  view.append(text ? element('span', text)
                   : element('span', 'Fix the compile errors to see this.', 'note'));
}

function renderIr(result) {
  const stages = result.stages;
  if (!stages.length) {
    view.append(element('span', 'Fix the compile errors to see this.', 'note'));
    return;
  }
  // Some passes run twice, so a name alone does not identify a stage.
  const seen = {};
  const ids = stages.map((s) => `${s.name} ${seen[s.name] = (seen[s.name] || 0) + 1}`);
  let index = ids.indexOf(state.stage);
  if (index < 0) index = stages.length - 1;

  $('stage-list').replaceChildren(...stages.map((stage, i) => {
    const button = element('button', stage.name);
    button.setAttribute('aria-pressed', String(i === index));
    button.title = `${stage.instructions} instructions`;
    button.append(element('small', stage.instructions));
    button.onclick = () => {
      state.stage = ids[i];
      render();
    };
    return button;
  }));

  const changes = index > 0 && $('diff').checked
      ? diffLines(stages[index - 1].ir, stages[index].ir) : null;
  if (!changes) {
    view.append(element('span', stages[index].ir));
    return;
  }
  // Runs of the same kind share an element.
  let run = [];
  let kind = changes[0]?.kind;
  const flush = () => {
    if (run.length) view.append(element('span', run.join('\n'), kind));
    run = [];
  };
  for (const line of changes) {
    if (line.kind !== kind) {
      flush();
      kind = line.kind;
    }
    run.push(line.text || ' ');
  }
  flush();
  // Show the first change, which may be far down.
  const first = view.querySelector('.added, .removed');
  view.scrollTop = first
      ? Math.max(0, first.getBoundingClientRect().top - view.getBoundingClientRect().top - 60)
      : 0;
}

// ---- Editor ----

const TOKENS = /(\/\/[^\n]*)|\b(fn|struct|var|if|else|while|return|true|false)\b|\b(int|float|bool)\b|\b(\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)\b|\b[A-Za-z_]\w*\b/g;
const CLASSES = ['tok-comment', 'tok-keyword', 'tok-type', 'tok-number'];

// The character index of a 1-based line and byte column.
function offsetOf(text, line, column) {
  let start = 0;
  for (let n = 1; n < line; ++n) {
    const next = text.indexOf('\n', start);
    if (next < 0) break;
    start = next + 1;
  }
  let bytes = column - 1;
  let at = start;
  const encoder = new TextEncoder();
  for (const c of text.slice(start)) {
    if (bytes <= 0 || c === '\n') break;
    bytes -= encoder.encode(c).length;
    at += c.length;
  }
  return at;
}

function highlight() {
  const text = source.value;
  const code = $('highlight').firstElementChild;
  const lines = text.split('\n').length;
  $('gutter').textContent = Array.from({ length: lines }, (_, i) => i + 1).join('\n');
  if (text.length > MAX_HIGHLIGHT) {
    code.textContent = text + '\n';
    return;
  }

  // Ranges to underline, from the diagnostics of this very text.
  const marks = (state.result?.text === text ? state.result.diagnostics : [])
      .map((d) => {
        const from = offsetOf(text, d.line, d.column);
        return [from, from + Math.max(1, d.length)];
      });
  const spans = []; // [from, to, class]
  for (const match of text.matchAll(TOKENS)) {
    const group = match.slice(1).findIndex((g) => g !== undefined);
    if (group >= 0) {
      spans.push([match.index, match.index + match[0].length, CLASSES[group]]);
    }
  }
  // Cut the text wherever a token or an underline starts or ends.
  const cuts = [...new Set([0, text.length,
    ...spans.flatMap((s) => [s[0], s[1]]), ...marks.flat()])]
      .filter((c) => c <= text.length).sort((a, b) => a - b);
  const nodes = [];
  let next = 0;
  for (let i = 0; i + 1 < cuts.length; ++i) {
    const [from, to] = [cuts[i], cuts[i + 1]];
    while (next < spans.length && spans[next][1] <= from) ++next;
    const classes = [];
    if (next < spans.length && spans[next][0] <= from) classes.push(spans[next][2]);
    if (marks.some(([a, b]) => a <= from && from < b)) classes.push('squiggle');
    const piece = text.slice(from, to);
    nodes.push(classes.length ? element('span', piece, classes.join(' '))
                              : document.createTextNode(piece));
  }
  nodes.push(document.createTextNode('\n'));
  code.replaceChildren(...nodes);
  syncScroll();
}

function syncScroll() {
  $('highlight').scrollTop = source.scrollTop;
  $('highlight').scrollLeft = source.scrollLeft;
  $('gutter').scrollTop = source.scrollTop;
}

function showDiagnostics() {
  const result = state.result;
  result.text = source.value;
  $('diagnostics').replaceChildren(...result.diagnostics.slice(0, 50).map((d) => {
    const item = element('li', d.message);
    item.prepend(element('b', `${d.line}:${d.column} ${d.code}`));
    item.onclick = () => {
      const from = offsetOf(source.value, d.line, d.column);
      source.focus();
      source.setSelectionRange(from, from + Math.max(1, d.length));
    };
    return item;
  }));
}

function setSource(text) {
  stopProgram();
  source.value = text;
  source.scrollTop = 0;
  source.scrollLeft = 0;
  state.result = null;
  state.stage = null;
  clearOutput();
  $('diagnostics').replaceChildren();
  highlight();
  render();
  compileSoon();
}

let loads = 0;
async function loadExample(file) {
  const load = ++loads;
  delete document.body.dataset.example;
  const text = await (await fetch(`examples/${file}`)).text();
  if (load !== loads) return; // Another one was chosen meanwhile.
  setSource(text);
  history.replaceState(null, '', `#${file.replace(/\.wc$/, '')}`);
  document.body.dataset.example = file;
}

// ---- Wiring ----

for (const pass of PASSES) {
  const label = document.createElement('label');
  const box = document.createElement('input');
  box.type = 'checkbox';
  box.id = `pass-${pass}`;
  box.checked = true;
  box.onchange = () => compileSoon();
  label.append(box, ` ${pass}`);
  $('passes').append(label);
}

source.addEventListener('input', () => {
  highlight();
  compileSoon();
});
source.addEventListener('scroll', syncScroll);
source.addEventListener('keydown', (event) => {
  if (event.key === 'Tab' && !event.shiftKey) {
    event.preventDefault();
    document.execCommand('insertText', false, '    ');
  }
});
document.addEventListener('keydown', (event) => {
  if (event.key === 'Enter' && (event.ctrlKey || event.metaKey)) {
    event.preventDefault();
    runProgram();
  } else if (event.key === 'Escape') {
    stopProgram();
  }
});
$('run').onclick = runProgram;
$('stop').onclick = stopProgram;
$('diff').onchange = render;
for (const tab of $('tabs').children) {
  tab.onclick = () => select(tab.dataset.view);
}

startCompiler();
startRunner();

const examples = await (await fetch('examples/index.json')).json();
$('examples').replaceChildren(...examples.map((e) => new Option(e.title, e.file)));
$('examples').onchange = () => loadExample($('examples').value);
const wanted = `${location.hash.slice(1)}.wc`;
if (examples.some((e) => e.file === wanted)) $('examples').value = wanted;
await loadExample($('examples').value);
