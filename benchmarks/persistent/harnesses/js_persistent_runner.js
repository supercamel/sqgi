// Persistent-state / escaping-object Node.js and GJS benchmark harness.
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
  for (const c of ['benchmarks/persistent', '../benchmarks/persistent']) {
    if (fileExists(`${c}/manifest.json`)) return c;
  }
  throw new Error('unable to locate benchmarks/persistent/manifest.json');
}

function loadGlobalScript(filePath, model) {
  // GJS eval scopes class declarations to one script. Load the model and
  // its persistent setup/step functions in that same scope.
  const shared = model ? readText(`${benchRoot}/../cases/${model}/${model}.js`) : '';
  const src = shared + '\n' + readText(filePath);
  if (isNode) vm.runInThisContext(src, { filename: filePath });
  else (0, eval)(src);
}

function runPersistIntLoop(state, stepFn, n) {
  let total = 0;
  for (let i = 0; i < n; i++) {
    total = (total + stepFn(state, i)) & 0x3fffffff;
  }
  return total;
}

function runPersistFloatLoop(state, stepFn, n) {
  let total = 0.0;
  for (let i = 0; i < n; i++) {
    total = total + stepFn(state, i);
  }
  return total;
}

const benchRoot = findBenchRoot();
const manifest = JSON.parse(readText(`${benchRoot}/manifest.json`));
const onlyCaseArg = args.find((a) => a.startsWith('--case='));
const onlyCase = onlyCaseArg ? onlyCaseArg.slice('--case='.length) : '';
const skipCheck = args.includes('--no-check');
const positional = args.filter((a) => !a.startsWith('--'));
const iterations = Number(positional[0] || 20000);
const warmups = Number(positional[1] || 5);

const selected = manifest.cases.filter((c) => !onlyCase || c.name === onlyCase);
if (selected.length === 0) throw new Error(`unknown persistent benchmark case: ${onlyCase}`);

for (const c of selected) {
  loadGlobalScript(`${benchRoot}/cases/${c.name}/${c.name}.js`, c.shared_model);
}

if (!skipCheck) {
  for (const k of selected) {
    const setupFn = globalThis[`${k.name}_setup`];
    const stepFn = globalThis[`${k.name}_step`];
    const st = setupFn();
    const actual = k.is_float ? runPersistFloatLoop(st, stepFn, k.check_n) : runPersistIntLoop(st, stepFn, k.check_n);
    if (!Number.isFinite(actual) || Math.abs(actual - k.expected) > k.epsilon) {
      throw new Error(`${k.name}: ${actual} expected ${k.expected}`);
    }
  }
}

const now = isNode ? () => process.hrtime.bigint() : () => glib.get_monotonic_time();
const elapsedUs = isNode ? (start) => Number(now() - start) / 1000 : (start) => now() - start;
const emit = isNode ? (line) => console.log(line) : (line) => print(line);

let sink = 0;
for (const k of selected) {
  const setupFn = globalThis[`${k.name}_setup`];
  const stepFn = globalThis[`${k.name}_step`];
  const n = iterations * k.scale;
  for (let w = 0; w < warmups; w++) {
    const ws = setupFn();
    sink += k.is_float ? runPersistFloatLoop(ws, stepFn, n) : runPersistIntLoop(ws, stepFn, n);
  }
  const st = setupFn();
  const start = now();
  const checksum = k.is_float ? runPersistFloatLoop(st, stepFn, n) : runPersistIntLoop(st, stepFn, n);
  const elapsed = elapsedUs(start);
  emit(`BENCH\t${k.name}\t${n}\t${(elapsed / n).toFixed(9)}\t${checksum}`);
}
emit(`SINK\t${sink}`);
