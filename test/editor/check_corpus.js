#!/usr/bin/env node
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const assert = require('node:assert/strict');
const { execFileSync } = require('node:child_process');
const { format, tokenize, signature } = require('../../editors/vscode/src/formatter');
const root = path.resolve(__dirname, '../..');
const sqgi = process.argv[2];
if (!sqgi) throw new Error('Usage: node test/editor/check_corpus.js /path/to/sqgi-with-kernels');
const files = execFileSync('git', ['ls-files', '-z', '--', '*.nut', '*.sqk'],
    { cwd: root, encoding: 'utf8' }).split('\0').filter(Boolean);
assert.ok(files.length, 'Empty formatter corpus');

function expand(file, source) {
    if (file !== 'tools/sqgipkg_lib/android/templates/main.nut') return source;
    // Same exact substitutions as tools/sqgipkg_lib/templates.nut.
    return source.replaceAll('@APPLICATION_ID@', '"org.example.App"').replaceAll('@NAME@', '"Example"');
}

const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'sqgi-format-corpus-'));
try {
    const before = path.join(temp, 'original'), after = path.join(temp, 'formatted');
    // Unlike Squirrel, the kernel language permits these control words as names.
    const identifiers = 'export f64 try(f64 x){f64 do=x; return do;}\n';
    const kernel = path.join(temp, 'control_names.sqk');
    fs.writeFileSync(kernel, identifiers);
    const probe = 'sqgi.kernel.load("control_names.sqk")';
    execFileSync(path.resolve(sqgi), ['-e', probe], { cwd: temp });
    fs.writeFileSync(kernel, format(identifiers));
    execFileSync(path.resolve(sqgi), ['-e', probe], { cwd: temp });
    for (const file of files) {
        const source = fs.readFileSync(path.join(root, file), 'utf8');
        let result;
        try { result = format(source); }
        catch (error) { throw new Error(file + ': ' + error.message); }
        assert.equal(format(result), result, 'idempotence: ' + file);
        assert.deepEqual(signature(tokenize(result)), signature(tokenize(source)), file);
        for (const [dir, text] of [[before, source], [after, result]]) {
            const target = path.join(dir, file);
            fs.mkdirSync(path.dirname(target), { recursive: true });
            fs.writeFileSync(target, expand(file, text));
        }
    }
    // Keep relative paths identical for __FILE__, debug info and kernel imports.
    // Compile without executing any of the programs in the corpus.
    const driver = path.join(temp, 'compile.nut');
    fs.writeFileSync(driver, `
foreach (p in vargv) {
    if (p.slice(-4) == ".sqk") sqgi.kernel.load(p)
    else writeclosuretofile(p + ".cnut", loadfile(p, true))
}
`);
    for (const cwd of [before, after]) {
        execFileSync(path.resolve(sqgi), [driver, ...files], { cwd, timeout: 120000, stdio: 'inherit' });
    }
    const scripts = files.filter(file => file.endsWith('.nut'));
    for (const file of scripts) {
        const read = dir => fs.readFileSync(path.join(dir, file + '.cnut'));
        assert.ok(read(before).equals(read(after)), 'Bytecode changed: ' + file);
    }
    console.log(`${scripts.length} scripts with identical bytecode, ${files.length - scripts.length} kernels compiled both ways`);
} finally { fs.rmSync(temp, { recursive: true, force: true }); }
