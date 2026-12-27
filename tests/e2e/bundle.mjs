// § Website: the JavaScript a first visit loads is at most 150 KB compressed (Brotli, as the
// gateway serves it). The first visit loads the page's scripts and modules it names and the
// worker; the chart library comes with the trade screen and is not counted.
//
//   node tests/e2e/bundle.mjs <the built terminal's directory>
//
// Prints `web.initial.js <kilobytes> KB` and exits 1 above the budget.

import { readFileSync, readdirSync, statSync } from 'node:fs';
import { join } from 'node:path';
import process from 'node:process';

const kBudget = 150 * 1024;
const directory = process.argv[2];
const page = readFileSync(join(directory, 'index.html'), 'utf8');
const named = [...page.matchAll(/(?:src|href)="\/(assets\/[^"]+\.js)"/g)].map((match) => match[1]);
const workers = readdirSync(join(directory, 'assets'))
  .filter((name) => name.startsWith('worker-') && name.endsWith('.js'))
  .map((name) => `assets/${name}`);
let total = 0;
for (const file of new Set([...named, ...workers])) {
  total += statSync(join(directory, `${file}.br`)).size;
}
const kilobytes = (total / 1024).toFixed(1);
process.stdout.write(`web.initial.js ${kilobytes} KB (budget 150 KB)\n`);
if (named.length === 0 || total > kBudget) {
  process.stderr.write(
    `bundle: the first visit loads ${kilobytes} KB of JavaScript, over 150 KB\n`,
  );
  process.exit(1);
}
