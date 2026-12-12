// Consolidated Node.js and GJS benchmark harness.
// Loads individual benchmark sources from benchmarks/cases/<name>/<name>.js
// according to benchmarks/manifest.json.
const isNode = typeof process !== 'undefined' && !!process.versions && !!process.versions.node;
const args = isNode ? process.argv.slice(2) : ARGV;
const glib = isNode ? null : imports.gi.GLib;
const fs = isNode ? require('fs') : null;
const pathMod = isNode ? require('path') : null;
const vm = isNode ? require('vm') : null;

function readText(filePath) {
  if (isNode) return fs.readFileSync(filePath, 'utf8');
  const [ok, bytes] = glib.file_get_contents(filePath);
  if (!ok) throw new Error(`unable to read ${filePath}`);
  return new TextDecoder('utf-8').decode(bytes);
}

function fileExists(filePath) {
  if (isNode) return fs.existsSync(filePath);
  return glib.file_test(filePath, glib.FileTest.IS_REGULAR);
}

function findBenchRoot() {
  if (isNode) return pathMod.resolve(__dirname, '..');
  const candidates = ['benchmarks', '../benchmarks', '../../benchmarks'];
  for (const c of candidates) {
    if (fileExists(`${c}/manifest.json`)) return c;
  }
  throw new Error('unable to locate benchmarks/manifest.json');
}

function loadGlobalScript(filePath) {
  const src = readText(filePath);
  if (isNode) {
    vm.runInThisContext(src, { filename: filePath });
  } else {
    (0, eval)(src);
  }
}

const benchRoot = findBenchRoot();
const manifest = JSON.parse(readText(`${benchRoot}/manifest.json`));
const onlyCaseArg = args.find((a) => a.startsWith('--case='));
const onlyCase = onlyCaseArg ? onlyCaseArg.slice('--case='.length) : '';
const setArg = args.find((a) => a.startsWith('--kernel-set='));
const kernelSet = setArg ? setArg.slice('--kernel-set='.length) : 'all';
const positional = args.filter((a) => !a.startsWith('--'));

const groups = Object.prototype.hasOwnProperty.call(manifest.sets, kernelSet) ? manifest.sets[kernelSet] : [kernelSet];
const selected = manifest.cases.filter((c) =>
  (kernelSet === 'all' || groups.includes(c.group || 'core')) && (!onlyCase || c.name === onlyCase));
if (selected.length === 0) throw new Error(`no matching benchmark in ${kernelSet}: ${onlyCase}`);

for (const c of selected) {
  loadGlobalScript(`${benchRoot}/cases/${c.name}/${c.name}.js`);
}

for (const k of selected) {
  const fn = globalThis[`${k.name}_kernel`];
  const actual = fn(k.check_n);
  if (!Number.isFinite(actual) || Math.abs(actual - k.expected) > k.epsilon) {
    throw new Error(`${k.name}: ${actual} expected ${k.expected}`);
  }
}

const now = isNode ? () => process.hrtime.bigint() : () => glib.get_monotonic_time();
const elapsedUs = isNode ? (start) => Number(now() - start) / 1000 : (start) => now() - start;
const emit = isNode ? (line) => console.log(line) : (line) => print(line);
const iterations = Number(positional[0] || 80000);
const warmups = Number(positional[1] || 5);
if (!Number.isSafeInteger(iterations) || iterations <= 0 || !Number.isSafeInteger(warmups) || warmups < 0) {
  throw new Error('iterations must be positive and warmups nonnegative integers');
}

let sink = 0;
for (const k of selected) {
  const fn = globalThis[`${k.name}_kernel`];
  const n = iterations * k.scale;
  for (let w = 0; w < warmups; w++) sink += fn(n);
  const start = now();
  const checksum = fn(n);
  const elapsed = elapsedUs(start);
  emit(`BENCH\t${k.name}\t${n}\t${(elapsed / n).toFixed(9)}\t${checksum}`);
}
emit(`SINK\t${sink}`);
