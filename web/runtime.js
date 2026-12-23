// The host side of a compiled module: the imports it needs, and the text of
// printed values and traps (SPEC.md sections 8 and 9). Used by the playground
// and by the Node runner the tests use.

export const TRAP_STATUS = 101;

const TRAPS = [
  'integer division by zero',
  'integer overflow',
  'array index out of bounds',
  'stack overflow',
];

// ECMAScript's Number-to-string gives SPEC.md's digits and its choice between
// positional and exponential form; only these cases differ.
export function formatFloat(v) {
  if (Number.isNaN(v)) return 'nan';
  if (v === Infinity) return 'inf';
  if (v === -Infinity) return '-inf';
  if (v === 0) return Object.is(v, -0) ? '-0.0' : '0.0';
  const s = String(v);
  return s.includes('.') || s.includes('e') ? s : s + '.0';
}

class Trap {
  constructor(kind, line, column) {
    this.message = `trap: ${TRAPS[kind]} at ${line}:${column}\n`;
  }
}

// The engine ran out of its own call stack. The language allows 5000 active
// calls; how many an engine allows depends on the host and on frame sizes.
function isHostStackOverflow(error) {
  return error instanceof RangeError ||
      /call stack|too much recursion/i.test(error && error.message);
}

// Runs `main` once. `write` receives each printed line, newline included.
// Returns {status: 'ok'}, {status: 'trap', message} or
// {status: 'host-stack'}; anything else is a compiler bug and is thrown.
export function run(bytes, write) {
  const env = {
    print_int: (v) => write(v.toString() + '\n'),
    print_float: (v) => write(formatFloat(v) + '\n'),
    print_bool: (v) => write(v ? 'true\n' : 'false\n'),
    trap: (kind, line, column) => {
      throw new Trap(kind, line, column);
    },
  };
  const module = new WebAssembly.Module(bytes);
  const instance = new WebAssembly.Instance(module, { env });
  try {
    instance.exports.main();
    return { status: 'ok' };
  } catch (error) {
    if (error instanceof Trap) return { status: 'trap', message: error.message };
    if (isHostStackOverflow(error)) return { status: 'host-stack' };
    throw error;
  }
}
