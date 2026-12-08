// Thin compatibility wrapper; individual benchmark sources live in benchmarks/cases/.
if (typeof process !== 'undefined' && process.versions && process.versions.node) {
  require('../../benchmarks/harnesses/js_runner.js');
} else {
  const [, bytes] = imports.gi.GLib.file_get_contents('benchmarks/harnesses/js_runner.js');
  (0, eval)(new TextDecoder('utf-8').decode(bytes));
}
