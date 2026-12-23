// Reads "bits text" lines from format_dump and checks web/runtime.js agrees.
//   format_dump N | node format_check.mjs
import { createInterface } from 'node:readline';

import { formatFloat } from '../../web/runtime.js';

const view = new DataView(new ArrayBuffer(8));
let checked = 0;
let wrong = 0;
for await (const line of createInterface({ input: process.stdin })) {
  const space = line.indexOf(' ');
  view.setBigUint64(0, BigInt('0x' + line.slice(0, space)));
  const got = formatFloat(view.getFloat64(0));
  const want = line.slice(space + 1);
  ++checked;
  if (got !== want && ++wrong <= 10) {
    console.log(`${line.slice(0, space)}: got ${got}, want ${want}`);
  }
}
console.log(`${checked} doubles, ${wrong} formatted differently`);
process.exitCode = checked > 0 && wrong === 0 ? 0 : 1;
