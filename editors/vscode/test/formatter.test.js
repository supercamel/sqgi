'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { format, tokenize, signature } = require('../src/formatter');
const cli = path.resolve(__dirname, '../../..', 'tools/sqgifmt');

test('spacing, indentation, kernel types and unary operators', () => {
    assert.equal(format('export f64 f( f64 x ){\nreturn sqrt(x*x)+ -x;\n}\n'),
        'export f64 f(f64 x) {\n    return sqrt(x * x) + -x;\n}\n');
    assert.equal(format('local a={x=1,y=[2,3]}\n'), 'local a = { x = 1, y = [2, 3] }\n');
});
test('preserves semicolon-optional statement boundaries and line endings', () => {
    assert.equal(format(''), '');
    assert.equal(format('  \t'), '');
    assert.equal(format('local x=1   '), 'local x = 1');
    for (const eol of ['\n', '\r\n', '\r']) {
        const s = ['function f(){', 'return', '-1', '}', '', ''].join(eol);
        const r = format(s);
        assert.deepEqual(signature(tokenize(r)), signature(tokenize(s)));
        assert.equal(format(r), r);
        assert.ok(r.endsWith(eol));
        assert.ok(!r.replaceAll(eol, '').match(/[\r\n]/));
    }
});
test('strings, comments, verbatim strings and BOM remain byte-identical', () => {
    const s = '\uFEFF#!/usr/bin/env sqgi\r\nfunction f(){\r\nlocal s=@"a ""quoted""\r\n  literal { // text\r\n"\r\n/* text\r\n * keep  spacing */\r\nreturn "\\\"{}" // untouched   \r\n}\r\n';
    const r = format(s);
    assert.deepEqual(signature(tokenize(r)), signature(tokenize(s)));
    assert.equal(format(r), r);
});
test('does not merge tokens into comments, literals or compound operators', () => {
    for (const s of ['x + +y\n', 'x - -y\n', 'a / *b\n', 'x < -y\n', 'x > >y\n', '1 . tostring()\n', 'local a = @ (x) x + 1\n']) {
        assert.deepEqual(signature(tokenize(format(s))), signature(tokenize(s)));
    }
});
test('tabs, comments before unbraced bodies, and multiple closing delimiters', () => {
    const s = 'function f(){\nif(x)\n// body\nreturn call([\n1,2\n]);\n}\n';
    const r = format(s, { tabSize: 2, insertSpaces: false });
    assert.equal(format(r, { tabSize: 2, insertSpaces: false }), r);
    assert.ok(r.includes('\n\tif (x)'));
});
test('rejects incomplete source and invalid formatting options', () => {
    for (const s of ['"abc', '/* abc', 'f(', '{]', '@"oops', '"a\nb"', '"a\\\nb"', 'local y=\n']) {
        assert.throws(() => format(s));
    }
    for (const tabSize of [0, -1, 17, NaN, 1.5]) assert.throws(() => format('x', { tabSize }));
    assert.throws(() => format('a . . .'), /would change tokens/);
    assert.throws(() => format('if (ok)\n// pending'), /Missing control body/);
});
test('CLI stdin, check, write, paths with spaces, and errors without modification', () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'sqgifmt-'));
    try {
        const file = path.join(dir, 'space name.nut');
        const bad = path.join(dir, 'bad.nut');
        fs.writeFileSync(file, 'local x=1\n'); fs.writeFileSync(bad, 'f(');
        const invoke = (args, input) => spawnSync(process.execPath, [cli, ...args], { input, encoding: 'utf8' });
        assert.equal(invoke(['--check', file]).status, 1);
        assert.equal(invoke(['--write', file, bad]).status, 2);
        assert.equal(fs.readFileSync(file, 'utf8'), 'local x=1\n');
        assert.equal(invoke(['--write', file]).status, 0);
        assert.equal(invoke(['--check', file]).status, 0);
        assert.equal(invoke([], 'local x=1\n').stdout, 'local x = 1\n');
        assert.equal(invoke(['--write'], 'x').status, 2);
        assert.equal(invoke(['-', file]).status, 2);
        assert.equal(invoke(['--write', '--check', file]).status, 2);
        assert.equal(invoke(['--help']).status, 0);
        assert.equal(invoke([file, bad]).status, 2);
        assert.equal(invoke(['--check', '-'], 'x\n').status, 0);
        assert.equal(invoke(['--check', '--', file, bad]).status, 2);
        assert.equal(invoke(['--indent', '2'], 'f(\nx\n)').stdout, 'f(\n  x\n)');
        assert.equal(invoke(['--tabs'], 'f(\nx\n)').stdout, 'f(\n\tx\n)');
        assert.equal(invoke([], Buffer.from([0xff])).status, 2);
        assert.equal(invoke(['--wat']).status, 2);
    } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test('write failures during staging leave every file intact and clean up temporary files', () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'sqgifmt-write-'));
    try {
        const files = ['a.nut', 'b.nut'].map(name => path.join(dir, name));
        for (const file of files) fs.writeFileSync(file, 'local value=123\n');
        // Fail after the second file has received a partial write.
        const hook = path.join(dir, 'partial.cjs');
        fs.writeFileSync(hook, [
            "const fs = require('node:fs');",
            'const write = fs.writeFileSync;',
            'let count = 0;',
            'fs.writeFileSync = function(file, data, options) {',
            '    if (++count === 2) {',
            '        write(file, data.slice(0, 3), options);',
            "        throw new Error('simulated partial write');",
            '    }',
            '    return write(file, data, options);',
            '};',
        ].join('\n'));
        const result = spawnSync(process.execPath, ['-r', hook, cli, '--write', ...files], { encoding: 'utf8' });
        assert.equal(result.status, 2);
        assert.match(result.stderr, /simulated partial write/);
        assert.deepEqual(fs.readdirSync(dir).sort(), ['a.nut', 'b.nut', 'partial.cjs']);
        for (const file of files) assert.equal(fs.readFileSync(file, 'utf8'), 'local value=123\n');
        // An editor saves the second source during staging. Neither the new
        // content nor the first input should be replaced by the stale batch.
        fs.writeFileSync(hook, [
            "const fs = require('node:fs');",
            'const sync = fs.fsyncSync;',
            'fs.fsyncSync = function(fd) {',
            "    fs.writeFileSync(process.argv.at(-1), 'local newer = 1\\n');",
            '    sync(fd);',
            '};',
        ].join('\n'));
        const stale = spawnSync(process.execPath, ['-r', hook, cli, '--write', ...files], { encoding: 'utf8' });
        assert.equal(stale.status, 2);
        assert.match(stale.stderr, /changed while formatting/);
        assert.equal(fs.readFileSync(files[0], 'utf8'), 'local value=123\n');
        assert.equal(fs.readFileSync(files[1], 'utf8'), 'local newer = 1\n');
        for (const bad of ['local y=\n', '"bad\nstring"', Buffer.from([0xff])]) {
            fs.writeFileSync(files[1], bad);
            const rejected = spawnSync(process.execPath, [cli, '-w', ...files], { encoding: 'utf8' });
            assert.equal(rejected.status, 2);
            assert.ok(rejected.stderr.includes(files[1]));
            assert.equal(fs.readFileSync(files[0], 'utf8'), 'local value=123\n');
            assert.deepEqual(fs.readFileSync(files[1]), Buffer.from(bad));
        }
    } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test('atomic writes preserve executable bits and symlinks', { skip: process.platform === 'win32' }, () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'sqgifmt-mode-'));
    try {
        const file = path.join(dir, '-run.nut'), alias = path.join(dir, 'alias.nut');
        fs.writeFileSync(file, '#!/usr/bin/env sqgi\nlocal x=1\n');
        fs.chmodSync(file, 0o751);
        const group = process.getgroups().find(id => id !== fs.statSync(file).gid);
        if (group !== undefined) fs.chownSync(file, process.getuid(), group);
        fs.symlinkSync('-run.nut', alias);
        const run = () => spawnSync(process.execPath, [cli, '-w', '--', 'alias.nut', '-run.nut'], { cwd: dir });
        assert.equal(run().status, 0);
        assert.equal(fs.statSync(file).mode & 0o777, 0o751);
        if (group !== undefined) assert.equal(fs.statSync(file).gid, group);
        assert.equal(fs.readlinkSync(alias), '-run.nut');
        assert.equal(fs.readFileSync(file, 'utf8'), '#!/usr/bin/env sqgi\nlocal x = 1\n');
        const inode = fs.statSync(file).ino;
        assert.equal(run().status, 0);
        assert.equal(fs.statSync(file).ino, inode);
        fs.linkSync(file, path.join(dir, 'hard.nut'));
        fs.writeFileSync(file, 'x=2\n');
        assert.equal(run().status, 2);
        assert.equal(fs.readFileSync(file, 'utf8'), 'x=2\n');
    } finally { fs.rmSync(dir, { recursive: true, force: true }); }
});

test('indentation follows complete control bodies and their matching else and while', () => {
    assert.equal(format('if (false) print(1)\nprint(2)\n'), 'if (false) print(1)\nprint(2)\n');
    assert.equal(format('if(x) ++a\n--b\n'), 'if (x) ++a\n--b\n');
    assert.equal(format('if(a)\nif(b)\nf()\nelse\ng()\nh()\n'),
        'if (a)\n    if (b)\n        f()\n    else\n        g()\nh()\n');
    assert.equal(format('if(a &&\nb)\n// comment\nf(\nx\n)\nelse if(c)\ng()\nh()\n'),
        'if (a &&\n        b)\n    // comment\n    f(\n        x\n    )\nelse if (c)\n    g()\nh()\n');
    assert.equal(format('do\n++n\nwhile(n<2)\nprint(n)\n'),
        'do\n    ++n\nwhile (n < 2)\nprint(n)\n');
    assert.equal(format('do ++n while(n<2)\nprint(n)\n'), 'do ++n while (n < 2)\nprint(n)\n');
    assert.equal(format('promise.catch(handler)\nnext()\n'), 'promise.catch(handler)\nnext()\n');
    assert.equal(format('do\ntry\n++n\ncatch(e)\nf(e)\nwhile(n<2)\nprint(n)\n'),
        'do\n    try\n        ++n\n    catch (e)\n        f(e)\nwhile (n < 2)\nprint(n)\n');
    assert.equal(format('try\nprint\n("test")\ncatch(e){}\n'),
        'try\n    print\n    ("test")\ncatch (e) {}\n');
    assert.equal(format('switch(x){\ncase 1:\nf()\nbreak\ndefault:\ng()\n}'),
        'switch (x) {\ncase 1:\n    f()\n    break\ndefault:\n    g()\n}');
});

test('literal data, adjacent operators and template placeholders retain their meaning', () => {
    for (const comment of ['//', '#']) {
        const s = comment + ' title\r/*\nprint("*/a  b/*")\n// */\n';
        assert.equal(format(s), s);
    }
    assert.equal(format('print(1.2.3)\n'), 'print(1.2.3)\n');
    assert.equal(format('print(- --n)\n'), 'print(- --n)\n');
    assert.equal(format('return ::name\n'), 'return ::name\n');
    assert.equal(format('local x=@APP_ID@\n'), 'local x = @APP_ID@\n');
    assert.equal(format('export f64 f(f64 x){local try=x; f64 do=try; return do;}'),
        'export f64 f(f64 x) { local try = x; f64 do = try; return do; }');
});

test('prototype-named identifiers and control blocks remain ordinary syntax', () => {
    const s = 'class A{\nconstructor(x){\nthis.toString=x\n}\n}\nif(x)\n{\nf()\n}\n';
    const r = format(s);
    assert.equal(format(r), r);
    assert.ok(r.includes('if (x)\n{\n    f()'));
});

// These cases must preserve more than token order: Squirrel uses newlines as
// statement boundaries, and adding a scope can change local variable lifetime.
const safetyCases = {
    'line break in unbraced declaration': 'try\nlocal\nx=1\ncatch(e) {}\nprint("ok")\n',
    'multiline try expression': 'try\n(1)\n.tostring()\ncatch (e) {}\n',
    'multiline do expression': 'local i=0\ndo\ni+=1\n+1\nwhile(i<2)\nprint(i)\n',
    'bare CR within a line comment': '// title\r/*\nprint("*/a  b/*")\n// */\n',
    'root lookup in false arm': '::fallback <- 7\nprint(false ? 0 : ::fallback)\n',
    'unary minus before decrement': 'local n=3\nprint(- --n)\n',
    'nested unbraced controls': 'if (true)\nif (false)\nprint("bad")\nelse\nprint("ok")\n',
    'multiline unbraced call': 'if (true)\nprint(\n"ok"\n)\n',
    'unbraced local scope': 'if (true)\nlocal value = 7\nprint(value)\n',
    'do while terminator': 'local n=0\ndo\n++n\nwhile (n < 2)\nprint(n)\n',
    'control text inside literal': 'local s=@"text\nif (true)\nliteral body\nend"\nprint(s)\n',
    'control text inside comment': '/*\nif (true)\ncomment body\n*/\nprint("ok")\n',
    'comment as unbraced body prefix': 'if (true)\n/* explanation */\nprint("ok")\n',
    'same-line body followed by return boundary': 'function f() { return\n7\n}\nprint(f())\n',
    'function expression invocation': 'print((function() { return 7 })())\n',
    'mixed line endings inside literals': 'local s=@"one\r\ntwo\nthree\r\nfour"\nprint(s)\r\n',
    'trailing comment after brace': 'if (true) { // keep body\nprint("ok")\n}\n',
};
for (const [name, source] of Object.entries(safetyCases)) {
    test(`safety: ${name}`, () => {
        const result = format(source);
        assert.deepEqual(signature(tokenize(result)), signature(tokenize(source)));
        assert.equal(format(result), result);
    });
}

test('formatted programs compile and behave identically in SQGI', t => {
    const runtime = process.env.SQGI_TEST_EXECUTABLE || 'sqgi';
    const probe = spawnSync(runtime, ['--version'], { encoding: 'utf8', timeout: 5000 });
    if (probe.error && probe.error.code === 'ENOENT' && !process.env.SQGI_TEST_EXECUTABLE) {
        t.skip('sqgi unavailable; set SQGI_TEST_EXECUTABLE to enable runtime checks');
        return;
    }
    assert.equal(probe.status, 0, probe.stderr);
    for (const [name, source] of Object.entries(safetyCases)) {
        const run = text => spawnSync(runtime, ['-e', text], { encoding: 'utf8', timeout: 5000 });
        const original = run(source);
        assert.equal(original.status, 0, `${name}: original: ${original.stderr}`);
        const formatted = run(format(source));
        assert.equal(formatted.status, 0, `${name}: formatted: ${formatted.stderr}`);
        assert.equal(formatted.stdout, original.stdout, name);
        assert.equal(formatted.stderr, original.stderr, name);
    }
});

test('repository demos and tests preserve tokens, line boundaries and idempotence', () => {
    const root = path.resolve(__dirname, '../../..');
    let checked = 0;
    function visit(dir) {
        for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
            const file = path.join(dir, entry.name);
            if (entry.isDirectory()) visit(file);
            else if (/\.(nut|sqk)$/.test(entry.name)) {
                const source = fs.readFileSync(file, 'utf8');
                const result = format(source);
                assert.deepEqual(signature(tokenize(result)), signature(tokenize(source)), file);
                assert.equal(format(result), result, file);
                ++checked;
            }
        }
    }
    visit(path.join(root, 'demo'));
    visit(path.join(root, 'test'));
    assert.ok(checked > 0, 'repository corpus must not be empty');
});
