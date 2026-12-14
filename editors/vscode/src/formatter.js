'use strict';

// Keep token spelling and every source line boundary intact. In Squirrel a
// newline can terminate a statement, and changing it can change the program.
const operators = ['<=>', '>>>', '<<=', '>>=', '...', '==', '!=', '<=', '>=', '<-',
    '++', '--', '+=', '-=', '*=', '/=', '%=', '&&', '||', '<<', '>>', '::', '</', '/>'];
// SQLexer::ReadNumber consumes adjacent dots even after a decimal or exponent.
// Keep the whole spelling together, including unusual inputs such as 1.2.3.
const number = /^(?:0[xX][\da-fA-F]+|(?:\d+|\.\d+)(?:\.\d*|[eE][+-]?\d+)*)/;
const word = /^[\p{L}_$][\p{L}\p{N}_$]*/u;
const placeholder = /^@[A-Z_][A-Z_0-9]*@/;
const close = Object.assign(Object.create(null), { '}': '{', ')': '(', ']': '[' });
const opens = new Set(['{', '(', '[']);
const controls = new Set(['if', 'for', 'foreach', 'while', 'switch', 'catch']);
const prefixWords = new Set(['return', 'throw', 'yield', 'await', 'resume', 'delete', 'clone', 'typeof', 'in', 'case', 'do', 'else', 'try']);
const binary = new Set(['=', '<-', '+', '-', '*', '/', '%', '+=', '-=', '*=', '/=', '%=',
    '==', '!=', '<', '>', '<=', '>=', '<=>', '&&', '||', '&', '|', '^', '<<', '>>', '>>>', '?', ':']);
const continuation = new Set([...binary, '.', ',', 'in', 'instanceof']);

function tokenize(source) {
    const tokens = [];
    let pos = 0, line = 0;
    function take(end, kind) {
        const text = source.slice(pos, end);
        tokens.push({ text, kind, line });
        line += (text.match(/\r\n|\r|\n/g) || []).length;
        pos = end;
    }
    while (pos < source.length) {
        const rest = source.slice(pos), c = source[pos];
        if (pos === 0 && c === '\uFEFF') { take(pos + 1, 'bom'); continue; }
        const ws = /^[ \t\v\f]+/.exec(rest);
        if (ws) { take(pos + ws[0].length, 'space'); continue; }
        const nl = /^(?:\r\n|\r|\n)/.exec(rest);
        if (nl) { take(pos + nl[0].length, 'newline'); continue; }
        if (rest.startsWith('//') || c === '#') {
            // Both compilers consume line comments through a bare CR. Splitting
            // there can misread comment text as the start of a block comment.
            let end = source.indexOf('\n', pos);
            if (end < 0) end = source.length;
            else if (source[end - 1] === '\r') --end;
            take(end, 'comment'); continue;
        }
        if (rest.startsWith('/*')) {
            const end = source.indexOf('*/', pos + 2);
            if (end < 0) throw new Error(`Unterminated block comment on line ${line + 1}`);
            take(end + 2, 'comment'); continue;
        }
        // Project templates are expanded by exact spelling before compilation.
        const marker = c === '@' && placeholder.exec(rest);
        if (marker) { take(pos + marker[0].length, 'placeholder'); continue; }
        const verbatim = rest.startsWith('@"');
        if (verbatim || c === '"' || c === "'") {
            const quote = verbatim ? '"' : c;
            let end = pos + (verbatim ? 2 : 1), closed = false;
            for (; end < source.length; ++end) {
                if (!verbatim && source[end] === '\n') break;
                if (!verbatim && source[end] === '\\') {
                    if (source[++end] === '\n') break;
                    continue;
                }
                if (source[end] === quote) {
                    if (verbatim && source[end + 1] === '"') { ++end; continue; }
                    ++end; closed = true; break;
                }
            }
            if (!closed) throw new Error(`Unterminated string on line ${line + 1}`);
            take(end, 'string'); continue;
        }
        const numeric = number.exec(rest);
        if (numeric) { take(pos + numeric[0].length, 'number'); continue; }
        const identifier = word.exec(rest);
        if (identifier) { take(pos + identifier[0].length, 'word'); continue; }
        const op = operators.find(value => rest.startsWith(value));
        take(pos + (op ? op.length : 1), 'punct');
    }
    return tokens;
}

function signature(tokens) {
    return tokens.filter(t => t.kind !== 'space').map(t => [t.kind, t.text]);
}

// Compare directly without serializing two complete token streams for every
// format-on-save. Only horizontal whitespace may differ.
function sameTokens(original, formatted) {
    let i = 0;
    for (const t of formatted) {
        if (t.kind === 'space') continue;
        while (original[i]?.kind === 'space') ++i;
        const expected = original[i++];
        if (expected?.kind !== t.kind || expected.text !== t.text) return false;
    }
    while (original[i]?.kind === 'space') ++i;
    return i === original.length;
}

// Mark the physical lines occupied by unbraced statements. Pairing delimiters
// lets us skip a whole condition or call, including nested and multiline ones.
// The returned ranges affect indentation only. Never synthesize braces.
function bodyIndents(tokens) {
    const code = tokens.filter(t => !['space', 'newline', 'comment', 'bom'].includes(t.kind));
    const levels = new Int32Array((tokens.at(-1)?.line ?? 0) + 2);
    const stack = [], pairs = new Map(), handled = new Set();
    for (const [i, t] of code.entries()) {
        if (code[i - 1]?.text === '.') t.member = true;
        if (opens.has(t.text)) stack.push(i);
        if (close[t.text]) {
            const open = stack.pop();
            if (code[open]?.text !== close[t.text]) {
                throw new Error(`Unmatched ${t.text} on line ${t.line + 1}`);
            }
            pairs.set(open, i);
        }
    }
    if (stack.length) throw new Error('Unclosed delimiter; fix the syntax before formatting');
    if (binary.has(code.at(-1)?.text)) throw new Error('Missing operand at end of input');

    function body(header, clause = null) {
        const first = header + 1;
        if (!code[first]) throw new Error('Missing control body at end of input');
        const end = statement(first, clause);
        if (clause && (code[header].text === 'do' || code[header].text === 'try') &&
            code[end]?.text !== clause) return end;
        code[first].statementStart = true;
        if (code[first].text !== '{' && code[first].line > code[header].line && end > first) {
            ++levels[code[header].line + 1];
            --levels[code[end - 1].line + 1];
        }
        return end;
    }
    function statement(i, clause = null) {
        const head = code[i].text;
        if (head === '{') return pairs.get(i) + 1;
        if (head === 'do' || head === 'try') {
            handled.add(i);
            const tail = head === 'do' ? 'while' : 'catch';
            const end = body(i, tail);
            // Kernels allow do and try as identifiers. Only a matching
            // trailing clause establishes the Squirrel control form.
            if (code[end]?.text !== tail || code[end + 1]?.text !== '(') return end;
            handled.add(end);
            const header = pairs.get(end + 1);
            return head === 'do' ? header + 1 : body(header, clause);
        }
        if (controls.has(head) && code[i + 1]?.text === '(') {
            handled.add(i);
            const end = body(pairs.get(i + 1), clause);
            return head === 'if' && code[end]?.text === 'else' ? body(end, clause) : end;
        }
        // A simple statement can span several lines inside a call or after
        // an operator. Stop before an enclosing delimiter or a dangling else.
        while (i < code.length && !close[code[i].text] && code[i].text !== 'else') {
            i = pairs.get(i) ?? i;
            const last = code[i++];
            const next = code[i];
            if (!next || last.text === ';' || (!next.member && ['while', 'catch'].includes(next.text))) break;
            // After do or try the trailing clause gives an explicit boundary.
            if (!clause && next.line > last.line && next.text !== '(' &&
                !continuation.has(last.text) && !continuation.has(next.text)) break;
        }
        return i;
    }
    for (const [i, t] of code.entries()) {
        if (!t.member && (controls.has(t.text) || t.text === 'do' || t.text === 'try') && !handled.has(i)) statement(i);
    }
    for (let i = 1; i < levels.length; ++i) levels[i] += levels[i - 1];
    return levels;
}

function format(source, options = {}) {
    const width = options.tabSize === undefined ? 4 : options.tabSize;
    if (!Number.isInteger(width) || width < 1 || width > 16) throw new Error('tabSize must be an integer from 1 to 16');
    const unit = options.insertSpaces === false ? '\t' : ' '.repeat(width);
    const tokens = tokenize(source), out = [], indents = bodyIndents(tokens);
    let start = true, prev = null, prevCode = null;
    let lineTokens = [], extraIndent = 0;
    let nesting = 0;
    function spacing(left, right) {
        const a = left.text, b = right.text;
        if (right.kind === 'comment' || left.kind === 'comment') return ' ';
        // Never turn separate punctuation/number tokens into a new token.
        if ((left.kind === 'punct' && right.kind === 'punct' &&
            (operators.includes(a + b) || operators.includes(a + b[0]) || a + b === '//' || a + b === '/*')) ||
            (a === '@' && right.kind === 'string') ||
            (a === '.' && right.kind === 'number') || (left.kind === 'number' && b === '.')) return ' ';
        if (b === '::' && (binary.has(a) || prefixWords.has(a) || a === ',')) return ' ';
        if (['.', '::'].includes(a) || ['.', '::'].includes(b)) return '';
        if ([',', ';', ')', ']'].includes(b)) return '';
        if (a === '(' || a === '[') return '';
        if (a === '{' && b === '}') return '';
        if (left.unary) return '';
        if ((b === '++' || b === '--') && !right.unary) return '';
        if (b === '(') return !left.member && (controls.has(a) || prefixWords.has(a)) ? ' ' : '';
        if (b === '[' && (left.kind === 'word' || [')', ']'].includes(a)) && !prefixWords.has(a)) return '';
        if (b === ':') return '';
        return ' ';
    }
    for (let i = 0; i < tokens.length; ++i) {
        const t = tokens[i];
        if (t.kind === 'space') continue;
        if (t.kind === 'bom') { out.push(t.text); continue; }
        if (t.kind === 'newline') {
            out.push(t.text); start = true; prev = null;
            const last = lineTokens[lineTokens.length - 1];
            if (last) {
                const label = last.text === ':' && ['case', 'default'].includes(lineTokens[0].text);
                extraIndent = !label && binary.has(last.text) ? 1 : 0;
            }
            lineTokens = [];
            continue;
        }
        t.unary = ['!', '~', '+', '-', '++', '--'].includes(t.text) &&
            (!prevCode || t.statementStart || prevCode.unary || (start && ['++', '--'].includes(t.text)) ||
             binary.has(prevCode.text) || opens.has(prevCode.text) ||
             [',', ';'].includes(prevCode.text) || prefixWords.has(prevCode.text));
        if (start) {
            // A sequence such as }]); closes all three levels before indenting.
            let leadingCloses = 0;
            for (let j = i; j < tokens.length; ++j) {
                if (tokens[j].kind === 'space') continue;
                if (!close[tokens[j].text]) break;
                ++leadingCloses;
            }
            let depth = Math.max(0, nesting - leadingCloses) + indents[t.line];
            if (t.text === 'case' || t.text === 'default') depth = Math.max(0, depth - 1);
            if (!leadingCloses && t.text !== '{') depth += extraIndent;
            out.push(unit.repeat(depth)); start = false;
        } else {
            out.push(spacing(prev, t));
        }
        out.push(t.text); prev = t;
        if (t.kind === 'comment') continue;
        lineTokens.push(t); prevCode = t;
        if (opens.has(t.text)) ++nesting;
        else if (close[t.text]) --nesting;
    }
    const result = out.join('');
    // Compare against the untouched input, including every newline. Braces
    // and statement boundaries cannot be rewritten safely without a parser.
    if (!sameTokens(tokens, tokenize(result))) {
        throw new Error('Formatting would change tokens or line boundaries; source left unchanged');
    }
    return result;
}
module.exports = { format, tokenize, signature };
