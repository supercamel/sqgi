'use strict';
// Algorithm-equivalent port of test/bench_application_workloads.nut; Node and GJS share this file.
function makeInputs(seed) {
  const codes = [], words = [], next = [], weights = [];
  for (let i = 0; i < 4096; i++) {
    codes.push((i * 73 + seed * 19) % 1024);
    words.push('word_' + ((i * 37 + seed) % 257));
    next.push((i * 109 + 89 + seed * 2) % 4096);
    weights.push((i * 31 + seed) % 997);
  }
  return {codes, words, next, weights, seed};
}
function routeStep(acc, code, threshold) {
  let delta = 0;
  if (code < threshold) delta = code * 3 + 11;
  else delta = code * 7 + 23;
  return (acc + delta) % 1000003;
}
function routeEvents(n, data, threshold) {
  const codes = data.codes, size = codes.length;
  let acc = 17;
  for (let i = 0; i < n; i++) acc = routeStep(acc, codes[i % size], threshold);
  return acc;
}
function routeBalanced(n, data) { return routeEvents(n, data, 512); }
function routeSkewed(n, data) { return routeEvents(n, data, 1000); }
function priceEvent(price, quantity, category, cap) {
  price = price * quantity;
  if (quantity === 0) return 0;
  if (category < 2) return price + 17;
  if (price > cap) price = cap;
  return price + category * 3;
}
function pricingEvents(n, data) {
  const codes = data.codes, size = codes.length;
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const code = codes[i % size], price = code + 19, quantity = i % 11;
    sum = (sum + priceEvent(price, quantity, code % 7, 4000) + price + quantity) % 1000003;
  }
  return sum;
}
function filterStep(previous, sample, mode) {
  if (mode < 3) return previous * 0.75 + sample * 0.25;
  return previous * 0.5 + sample * 0.5;
}
function filterStream(n, data) {
  const codes = data.codes, size = codes.length;
  let value = 0.5, sum = 0.0;
  for (let i = 0; i < n; i++) {
    value = filterStep(value, codes[i % size], i % 5);
    sum += value * 0.0001;
  }
  return sum + value;
}
function recordUpdates(n, data, size) {
  const records = [];
  for (let i = 0; i < size; i++) {
    if (i % 2 === 0) records.push({balance: i % 97, count: 0, weight: i % 7 + 1});
    else records.push({weight: i % 7 + 1, count: 0, balance: i % 97});
  }
  let sum = 0;
  const seed = data.seed;
  for (let i = 0; i < n; i++) {
    const row = records[(i * 73 + seed) % size];
    row.balance = (row.balance + i % 31 + row.weight) % 1009;
    row.count += 1;
    sum = (sum + row.balance * row.weight + row.count) % 1000003;
  }
  return sum;
}
function records64(n, data) { return recordUpdates(n, data, 64); }
function records4096(n, data) { return recordUpdates(n, data, 4096); }
function wordCount(n, data) {
  const words = data.words, size = words.length, counts = Object.create(null);
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const key = words[i % size];
    if (key in counts) counts[key] += 1;
    else counts[key] = 1;
    sum = (sum + counts[key] * key.length) % 1000003;
  }
  return sum;
}
function graphWalk(n, data) {
  const next = data.next, weights = data.weights;
  let cursor = data.seed % 4096, sum = 0;
  for (let i = 0; i < n; i++) {
    cursor = next[cursor];
    sum = (sum + weights[cursor]) % 1000003;
  }
  return sum + cursor;
}
const headerNames = ["host", "date", "connection", "content-type", "date", "x-request-id", "transfer-encoding", "cache-control"];
const knownCodes = new Map([['host', 1], ['date', 2], ['content-type', 4], ['cache-control', 8]]);
const hop = new Set(['connection', 'transfer-encoding']);
function headerCode(key) {
  return knownCodes.has(key) ? knownCodes.get(key) : null;
}
function headerLookup(n, data) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const code = headerCode(headerNames[(i + data.seed) & 7]);
    if (code !== null) sum += code;
  }
  return sum;
}
function headerFilter(n, data) {
  let sum = 0, seen = new Set();
  for (let i = 0; i < n; i++) {
    if ((i & 7) === 0) seen = new Set();
    const name = headerNames[(i + data.seed) & 7];
    if (hop.has(name) || seen.has(name)) continue;
    seen.add(name);
    sum += name.length;
  }
  return sum;
}
const replyKeys = ["content-type", "content-length", "cache-control", "date", "vary", "x-request-id", "set-cookie", "server", "connection", "set-cookie", "x-content-type-options"];
const replyValues = ["application/json", "42", "no-store", "Mon, 14 Dec 2026 00:00:00 GMT", "Origin", "abc-001", "a=b", "example", "keep-alive", "b=c", "nosniff"];
function headerBytes(n, data) {
  let sum = 0, seen = new Set();
  for (let i = 0; i < n; i++) {
    if (i % 11 === 0) seen = new Set();
    const slot = (i + data.seed) % 11;
    const key = replyKeys[slot];
    if (hop.has(key) || (seen.has(key) && key !== 'set-cookie')) continue;
    seen.add(key);
    sum += key.length + replyValues[slot].length + 4;
  }
  return sum;
}
function headerBounds(n, data) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const slot = (i + data.seed) % 11;
    const key = replyKeys[slot], value = replyValues[slot];
    if (key.length > 16 || value.length > 24) continue;
    sum += key.length + value.length;
  }
  return sum;
}
const replyBlock = replyKeys.map((key, i) => key + ': ' + replyValues[i]).join('\r\n');
function headerLines(n, data) {
  let sum = 0, lines;
  for (let i = 0; i < n; i++) {
    if (i % 11 === 0) lines = replyBlock.split('\r\n', 12);
    const line = lines[(i + data.seed) % 11];
    const colon = line.indexOf(':');
    sum += line.length - colon - 2;
  }
  return sum;
}
const replies = [
  '..HTTP/1.1 200 OK\r\n' + replyBlock + '\r\n\r\n{}',
  '..HTTP/1.1 204 No Content\r\nserver: example\r\n\r\n',
];
const fragments = [replies[0], replies[0].slice(0, -3), replies[1], replies[1].slice(0, -1)];
function headerEnd(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const buffer = fragments[(i + data.seed) & 3];
    const end = buffer.indexOf('\r\n\r\n', 2);
    if (end >= 0) sum += end + 4 - 2;
  }
  return sum;
}
function headerBlock(n, data) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const buffer = replies[(i + data.seed) & 1];
    const end = buffer.indexOf('\r\n\r\n', 2);
    if (end < 0) continue;
    const lines = buffer.slice(2, end).split('\r\n', 13);
    sum += lines.length + lines[0].length + lines[lines.length - 1].length;
  }
  return sum;
}
function headerWalk(n, data) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const buffer = replies[(i + data.seed) & 1];
    const end = buffer.indexOf('\r\n\r\n', 2);
    if (end < 0) continue;
    const lines = buffer.slice(2, end).split('\r\n', 13);
    for (const [index, line] of lines.entries()) {
      if (index === 0) continue;
      const colon = line.indexOf(':');
      sum += index * (line.length - colon - 2);
    }
  }
  return sum;
}
const heads = [
  replyKeys.map((key, i) => [key, replyValues[i]]),
  [['x-extra', '1'], ['connection', 'x-extra'], ['date', 'today']],
];
function headerPairs(n, data) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const pairs = heads[(i + data.seed) & 1], seen = new Set();
    let extra = null;
    for (const pair of pairs) if (pair[0] === 'connection') extra = pair[1];
    for (const pair of pairs) {
      const name = pair[0], value = pair[1];
      if (hop.has(name) || name === extra || name === 'server') continue;
      if (seen.has(name) && name !== 'set-cookie') throw new Error('repeated field');
      seen.add(name);
      sum += name.length + value.length + 4;
    }
  }
  return sum;
}
const policyHeads = [heads[0], [['Content-Type', 'application/json'], ['Cache-Control', 'public'], ['Vary', 'Origin']]];
const privateFields = new Set(['cookie', 'authorization', 'www-authenticate']);
function headerPolicy(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    let cache = null, eligible = true;
    for (const pair of policyHeads[(i + data.seed) & 1]) {
      const name = pair[0].toLowerCase();
      if (name === 'cache-control') {
        if (cache !== null) throw new Error('duplicate Cache-Control');
        cache = pair;
      }
      if (name === 'set-cookie' || privateFields.has(name)) eligible = false;
    }
    if (eligible) sum += 1;
    sum += cache[1].length;
  }
  return sum;
}
const defaults = [
    ["X-Frame-Options", "DENY"],
    ["Content-Security-Policy", "default-src 'self'"],
    ["X-Content-Type-Options", "nosniff"],
    ["Referrer-Policy", "no-referrer"],
    ["Cross-Origin-Resource-Policy", "same-origin"],
    ["Cross-Origin-Opener-Policy", "same-origin"]
];
const complete = [['Cache-Control', 'no-store'], ['Content-Type', 'application/json'],
  ...defaults.map(row => row.slice())];
const edited = complete.slice(0, -1);
edited.push(['Cross-Origin-Opener-Policy', 'same-origin-allow-popups']);
const variants = [complete, edited, complete.slice(0, -1), complete];
function matchRows(headers, start, pattern) {
  if (headers.length - start < pattern.length) return false;
  for (let i = 0; i < pattern.length; ++i) {
    const row = headers[start + i], expected = pattern[i];
    if (!Array.isArray(row) || row.length !== 2 ||
        row[0] !== expected[0] || row[1] !== expected[1]) return false;
  }
  return true;
}
function validField(s) {
  if (typeof s !== 'string') return false;
  for (let i = 0; i < s.length; ++i) {
    const c = s.charCodeAt(i);
    if ((c < 32 && c !== 9) || c > 126) return false;
  }
  return true;
}
function checkFields(lines, limit, count) {
  if (!lines.length) return 400;
  if (lines.length - 1 > count) return 431;
  let size = 2;
  for (const line of lines) {
    size += line.length + 2;
    if (size > limit) return 431;
    if (!validField(line)) return 400;
  }
  return 0;
}
const validators = {matches: matchRows, check: checkFields};
const request = ['GET /books/dune HTTP/1.1', 'Host: localhost', 'Accept:\tapplication/json', 'Connection: keep-alive'];
const invalid = request.slice(0, -1);
invalid.push('X-Test: bad\x00value');
const requests = [request, invalid, request, invalid];
const budgets = [256, 256, 256, 84];
function headerDefaults(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i)
    if (validators.matches(variants[(i + data.seed) & 3], 2, defaults)) ++sum;
  return sum;
}
function requestFields(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const j = (i + data.seed) & 3;
    sum += validators.check(requests[j], budgets[j], 3);
  }
  return sum;
}
function headerPresence(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const present = new Set();
    for (const pair of policyHeads[(i + data.seed) & 1]) present.add(pair[0].toLowerCase());
    for (const pair of defaults)
      if (!present.has(pair[0].toLowerCase())) sum += pair[1].length;
  }
  return sum;
}
const mimePair = ["Content-Type", "application/json"];
const sharedPair = ["Cache-Control", "public, max-age=60"];
const sharedReply = [mimePair, sharedPair];
const cacheReplies = [sharedReply, sharedReply, [mimePair],
  [mimePair, sharedPair, ["cache-control", "no-store"]]];
function cacheRewrite(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const j = (i + data.seed) & 3;
    const headers = [];
    let cache = null, duplicate = false;
    for (const pair of cacheReplies[j]) headers.push(pair.slice());
    for (const pair of headers) {
      if (pair[0].toLowerCase() !== "cache-control") continue;
      if (cache !== null) { duplicate = true; break; }
      cache = pair;
    }
    if (duplicate) { sum += 502; continue; }
    if (cache === null) headers.push(["Cache-Control", "no-store"]);
    else if (j & 1) cache[1] = "no-store";
    sum += headers[1][1].length;
  }
  return sum;
}
const cacheRequests = [
  {method: "GET", headers: {}},
  {method: "HEAD", headers: {}},
  {method: "GET", headers: {cookie: ""}},
  {method: "HEAD", headers: {authorization: ""}},
  {method: "GET", headers: {"proxy-authorization": "Example"}},
  {method: "GET", headers: {accept: "application/json"}},
  {method: "POST", headers: {}},
  {method: "OPTIONS", headers: {}},
];
function cacheEligibility(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const j = (i + data.seed) & 7;
    const req = cacheRequests[j], h = req.headers;
    const cacheable = (req.method === "GET" || req.method === "HEAD") &&
      !("cookie" in h) && !("authorization" in h) && !("proxy-authorization" in h);
    if (cacheable) sum += 1 << j;
  }
  return sum;
}
const fieldTemplates = new Map(), wireFields = [];
for (const [key, value] of complete) {
  const raw = key + ": " + value;
  fieldTemplates.set(raw, [key.toLowerCase(), value]);
  wireFields.push(raw);
}
wireFields.splice(1, 0, "Server-Timing: db;dur=1.110");
wireFields.push("Date: Tue, 15 Dec 2026 06:39:43 GMT", "Content-Length: 36");
function decodeField(raw) {
  if (fieldTemplates.has(raw)) return fieldTemplates.get(raw).slice();
  const colon = raw.indexOf(":");
  return [raw.slice(0, colon).toLowerCase(), raw.slice(colon + 1).trim()];
}
function headerTemplates(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const j = (i + data.seed) % wireFields.length;
    const pair = decodeField(wireFields[j]);
    sum += (j + 1) * (pair[0].length + pair[1].length);
    pair[1] = "";
  }
  return sum;
}
const planPolicy = {maxAge: 60};
function inspectPlan(policy, secure, cacheable) {
  return {policy, secure, origin: null, preflight: false, method: null, headers: [], cacheable};
}
function requestPlan(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const j = (i + data.seed) & 3;
    const plan = inspectPlan(planPolicy, (j & 1) !== 0, (j & 2) === 0);
    plan.handshake = null;
    plan.recheck = null;
    plan.choice = null;
    plan.bodyBytes = j * 1024;
    plan.handlerMs = 250;
    sum += plan.bodyBytes;
    if (plan.secure) sum += plan.handlerMs;
    if (plan.cacheable) sum += plan.policy.maxAge;
  }
  return sum;
}
const admissionLimits = {bodyBytes: 2048, handlerMs: 250};
function admissionLimitsCheck(n, data) {
  let sum = 0;
  for (let i = 0; i < n; ++i) {
    const size = ((i + data.seed) & 3) * 1024;
    const plan = inspectPlan(planPolicy, true, false);
    plan.bodyBytes = admissionLimits.bodyBytes;
    plan.handlerMs = admissionLimits.handlerMs;
    if (size > plan.bodyBytes) sum += 413;
    else sum += plan.handlerMs;
  }
  return sum;
}
function headerRecord(n, data) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const slot = (i + data.seed) % 11;
    const field = {name: replyKeys[slot], value: replyValues[slot], index: slot};
    if (field.name === 'connection') continue;
    sum += field.value.length + field.index;
  }
  return sum;
}
const events = ['open', 'open', 'open', 'close', 'open', 'close', 'close', 'close'];
function connectionCounts(n, data) {
  const counts = {active: 0, accepted: 0, refused: 0};
  for (let i = 0; i < n; i++) {
    const event = events[(i + data.seed) & 7];
    if (event === 'open') {
      if (counts.active === 2) ++counts.refused;
      else {
        ++counts.active;
        ++counts.accepted;
      }
    } else if (counts.active > 0) --counts.active;
  }
  return counts.accepted + counts.refused * 3 + counts.active;
}
const isNode = typeof process !== 'undefined';
const args = isNode ? process.argv.slice(2) : ARGV;
function parameterBytes(n, data) {
  let sum = 0;
  for (let i = 0; i < n; i++) {
    const id = ((i + data.seed) & 2047) - 128;
    const text = id.toString();
    sum += 4 + text.length;
  }
  return sum;
}
const iterations = Number(args[0] || 200000), warmups = Number(args[1] || 5);
const data = makeInputs(Number(args[2] || 17));
const now = isNode ? () => Number(process.hrtime.bigint()) / 1000
                   : () => imports.gi.GLib.get_monotonic_time();
const output = isNode ? line => console.log(line) : line => print(line);
const cases = [
  ['route_balanced', routeBalanced], ['route_skewed', routeSkewed],
  ['pricing_events', pricingEvents], ['filter_stream', filterStream],
  ['records_64', records64], ['records_4096', records4096],
  ['word_count', wordCount], ['graph_walk', graphWalk],
  ['header_lookup', headerLookup], ['header_filter', headerFilter],
  ['header_bytes', headerBytes], ['header_bounds', headerBounds],
  ['header_lines', headerLines], ['header_record', headerRecord],
  ['connection_counts', connectionCounts], ['header_block', headerBlock],
  ['parameter_bytes', parameterBytes], ['header_walk', headerWalk],
  ['header_pairs', headerPairs], ['header_policy', headerPolicy],
  ['header_defaults', headerDefaults], ['request_fields', requestFields],
  ['header_end', headerEnd], ['header_presence', headerPresence],
  ['request_plan', requestPlan], ['admission_limits', admissionLimitsCheck],
  ['cache_rewrite', cacheRewrite], ['cache_eligibility', cacheEligibility],
  ['header_templates', headerTemplates],
];
for (const [name, fn] of cases) {
  let warm;
  for (let w = 0; w < warmups; w++) warm = fn(iterations, data);
  const start = now(), checksum = fn(iterations, data), elapsed = now() - start;
  if (warmups > 0 && checksum !== warm) throw new Error('unstable application checksum');
  output(['BENCH', name, iterations, (elapsed / iterations).toFixed(9), checksum].join('\t'));
}
