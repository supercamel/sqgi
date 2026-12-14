'use strict';
const fs = require('node:fs');
const path = require('node:path');
const { randomUUID } = require('node:crypto');
const { format } = require('./formatter');

function writeBatch(results) {
    // Complete every write beside its destination before replacing any input.
    // A rename is atomic for one file. A group of renames is not a transaction.
    const staged = new Map();
    try {
        for (const item of results) {
            if (item.text === item.result) continue;
            const target = fs.realpathSync(item.path); // Keep symlinks intact.
            if (staged.has(target)) continue;
            const stat = fs.statSync(target);
            if (!stat.isFile() || stat.nlink > 1) {
                throw new Error(`${item.path}: cannot replace a non-regular or hard-linked file`);
            }
            fs.accessSync(target, fs.constants.W_OK);
            const temp = path.join(path.dirname(target), `.sqgifmt-${randomUUID()}`);
            const fd = fs.openSync(temp, 'wx', 0o600);
            staged.set(target, { temp, item });
            try {
                fs.writeFileSync(fd, item.result, 'utf8');
                if (process.platform !== 'win32') {
                    const created = fs.fstatSync(fd);
                    if (created.uid !== stat.uid || created.gid !== stat.gid) {
                        fs.fchownSync(fd, stat.uid, stat.gid);
                    }
                }
                fs.fchmodSync(fd, stat.mode & 0o777);
                fs.fsyncSync(fd);
            } finally { fs.closeSync(fd); }
        }
        for (const [target, { item }] of staged) {
            if (fs.realpathSync(item.path) !== target || !fs.readFileSync(target).equals(Buffer.from(item.text))) {
                throw new Error(`${item.path}: changed while formatting`);
            }
        }
        for (const [target, { temp }] of staged) {
            fs.renameSync(temp, target);
            staged.delete(target);
        }
    } finally {
        for (const { temp } of staged.values()) fs.rmSync(temp, { force: true });
    }
}

function main(args) {
    try {
        let write = false, check = false;
        const paths = [], options = {};
        for (let i = 0; i < args.length; ++i) {
            const arg = args[i];
            if (arg === '--help' || arg === '-h') {
                process.stdout.write('Usage: sqgifmt [--check | --write] [--tabs] [--indent N] [--] [FILE ...]\nWithout files, reads stdin and writes formatted source to stdout.\n--check exits 1 when formatting differs; errors exit 2.\n'); return;
            }
            if (arg === '--') { paths.push(...args.slice(i + 1)); break; }
            if (arg === '--write' || arg === '-w') write = true;
            else if (arg === '--check') check = true;
            else if (arg === '--tabs') options.insertSpaces = false;
            else if (arg === '--indent') options.tabSize = Number(args[++i]);
            else if (arg.startsWith('-') && arg !== '-') throw new Error(`Unknown option: ${arg}`);
            else paths.push(arg);
        }
        if (write && check) throw new Error('--write and --check are mutually exclusive');
        if (!paths.length) paths.push('-');
        if (paths.includes('-') && (paths.length > 1 || write)) throw new Error('stdin cannot be combined with files or --write');
        if (paths.length > 1 && !write && !check) throw new Error('Multiple files require --write or --check');
        const decoder = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true });
        const results = paths.map(file => {
            const bytes = fs.readFileSync(file === '-' ? 0 : file);
            try {
                const text = decoder.decode(bytes);
                return { path: file, text, result: format(text, options) };
            } catch (error) {
                throw new Error(`${file}: ${error.message}`);
            }
        });
        if (write) return writeBatch(results);
        for (const item of results) {
            if (check) {
                if (item.text !== item.result) { process.stderr.write(`${item.path}: needs formatting\n`); process.exitCode = 1; }
            } else process.stdout.write(item.result);
        }
    } catch (error) { process.stderr.write(`sqgifmt: ${error.message}\n`); process.exitCode = 2; }
}
module.exports = { main };
