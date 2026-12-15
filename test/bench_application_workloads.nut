// Independent application-component workloads. Exclude this file from PGO training.
local GLib = import("GLib")
function option_int(prefix, fallback) {
    foreach (arg in vargv) if (arg.find(prefix) == 0) return arg.slice(prefix.len()).tointeger()
    return fallback
}
function make_inputs(seed) {
    local codes = [], words = [], next = [], weights = []
    for (local i = 0; i < 4096; i++) {
        codes.append((i * 73 + seed * 19) % 1024)
        words.append("word_" + ((i * 37 + seed) % 257))
        next.append((i * 109 + 89 + seed * 2) % 4096)
        weights.append((i * 31 + seed) % 997)
    }
    return { codes = codes, words = words, next = next, weights = weights, seed = seed }
}
function route_step(acc, code, threshold) {
    local delta = 0
    if (code < threshold) delta = code * 3 + 11
    else delta = code * 7 + 23
    return (acc + delta) % 1000003
}
function route_events(n, data, threshold) {
    local codes = data.codes, size = codes.len(), acc = 17
    for (local i = 0; i < n; i++) acc = route_step(acc, codes[i % size], threshold)
    return acc
}
function route_balanced(n, data) { return route_events(n, data, 512) }
function route_skewed(n, data) { return route_events(n, data, 1000) }
function price_event(price, quantity, category, cap) {
    price = price * quantity
    if (quantity == 0) return 0
    if (category < 2) return price + 17
    if (price > cap) price = cap
    return price + category * 3
}
function pricing_events(n, data) {
    local codes = data.codes, size = codes.len(), sum = 0
    for (local i = 0; i < n; i++) {
        local code = codes[i % size], price = code + 19, quantity = i % 11
        sum = (sum + price_event(price, quantity, code % 7, 4000) + price + quantity) % 1000003
    }
    return sum
}
function filter_step(previous, sample, mode) {
    if (mode < 3) return previous * 0.75 + sample * 0.25
    return previous * 0.5 + sample * 0.5
}
function filter_stream(n, data) {
    local codes = data.codes, size = codes.len(), value = 0.5, sum = 0.0
    for (local i = 0; i < n; i++) {
        value = filter_step(value, codes[i % size], i % 5)
        sum += value * 0.0001
    }
    return sum + value
}
function record_updates(n, data, size) {
    local records = []
    for (local i = 0; i < size; i++) {
        // Alternate insertion order while retaining the same logical fields.
        if (i % 2 == 0) records.append({ balance = i % 97, count = 0, weight = i % 7 + 1 })
        else records.append({ weight = i % 7 + 1, count = 0, balance = i % 97 })
    }
    local sum = 0, seed = data.seed
    for (local i = 0; i < n; i++) {
        local row = records[(i * 73 + seed) % size]
        row.balance = (row.balance + i % 31 + row.weight) % 1009
        row.count += 1
        sum = (sum + row.balance * row.weight + row.count) % 1000003
    }
    return sum
}
function records_64(n, data) { return record_updates(n, data, 64) }
function records_4096(n, data) { return record_updates(n, data, 4096) }
function word_count(n, data) {
    local words = data.words, size = words.len(), counts = {}, sum = 0
    for (local i = 0; i < n; i++) {
        local key = words[i % size]
        if (key in counts) counts[key] += 1
        else counts[key] <- 1
        sum = (sum + counts[key] * key.len()) % 1000003
    }
    return sum
}
function graph_walk(n, data) {
    local next = data.next, weights = data.weights, cursor = data.seed % 4096, sum = 0
    for (local i = 0; i < n; i++) {
        cursor = next[cursor]
        sum = (sum + weights[cursor]) % 1000003
    }
    return sum + cursor
}
// Model the live proxy's lookup of optional metadata and per-response
// duplicate checks. Inputs outlive each batch, the seen table does not.
local headerNames = ["host", "date", "connection", "content-type", "date", "x-request-id", "transfer-encoding", "cache-control"]
local knownCodes = {host = 1, date = 2, ["content-type"] = 4, ["cache-control"] = 8}
local hop = {connection = true, ["transfer-encoding"] = true}
local function headerCode(key) {
    return key in knownCodes ? knownCodes[key] : null
}
function header_lookup(n, data) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local code = headerCode(headerNames[(i + data.seed) & 7])
        if (code != null) sum += code
    }
    return sum
}
function header_filter(n, data) {
    local sum = 0, seen = {}
    for (local i = 0; i < n; i++) {
        if ((i & 7) == 0) seen = {}
        local name = headerNames[(i + data.seed) & 7]
        if (name in hop || name in seen) continue
        seen[name] <- true
        sum += name.len()
    }
    return sum
}
// A sampled upstream reply had eleven fields. Account for the wire bytes
// of the fields retained after filtering, including repeatable cookies.
local replyKeys = ["content-type", "content-length", "cache-control", "date", "vary", "x-request-id", "set-cookie", "server", "connection", "set-cookie", "x-content-type-options"]
local replyValues = ["application/json", "42", "no-store", "Mon, 14 Dec 2026 00:00:00 GMT", "Origin", "abc-001", "a=b", "example", "keep-alive", "b=c", "nosniff"]
function header_bytes(n, data) {
    local sum = 0, seen = {}
    for (local i = 0; i < n; i++) {
        if (i % 11 == 0) seen = {}
        local slot = (i + data.seed) % 11
        local key = replyKeys[slot]
        if (key in hop || (key in seen && key != "set-cookie")) continue
        seen[key] <- true
        sum += key.len() + replyValues[slot].len() + 4
    }
    return sum
}
// Keep field construction outside the measurements. The small limits
// exercise both outcomes without creating large fixtures.
function header_bounds(n, data) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local slot = (i + data.seed) % 11
        local key = replyKeys[slot], value = replyValues[slot]
        if (key.len() > 16 || value.len() > 24) continue
        sum += key.len() + value.len()
    }
    return sum
}
local fields = []
foreach (i, key in replyKeys) fields.append(key + ": " + replyValues[i])
local replyBlock = fields.join("\r\n")
function header_lines(n, data) {
    local sum = 0, lines = null
    for (local i = 0; i < n; i++) {
        if (i % 11 == 0) lines = replyBlock.split("\r\n", 12)
        local line = lines[(i + data.seed) % 11]
        local colon = line.find(":")
        sum += line.len() - colon - 2
    }
    return sum
}
// Read a complete head from a buffer that also contains earlier and later
// bytes. Count a whole message per iteration, including the status line.
local replies = [
    "..HTTP/1.1 200 OK\r\n" + replyBlock + "\r\n\r\n{}",
    "..HTTP/1.1 204 No Content\r\nserver: example\r\n\r\n"
]
// A socket read can end one byte short of the terminator. Scan from
// the stream cursor and count wire bytes only for complete heads.
local fragments = [replies[0], replies[0].slice(0, -3), replies[1], replies[1].slice(0, -1)]
function header_end(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local buffer = fragments[(i + data.seed) & 3]
        local end = buffer.find("\r\n\r\n", 2)
        if (end != null) sum += end + 4 - 2
    }
    return sum
}
function header_block(n, data) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local buffer = replies[(i + data.seed) & 1]
        local end = buffer.find("\r\n\r\n", 2)
        if (end == null) continue
        local lines = buffer.slice(2, end).split("\r\n", 13)
        sum += lines.len() + lines[0].len() + lines[lines.len() - 1].len()
    }
    return sum
}
// The proxy receives parsed pairs. A field named by Connection can
// precede it, so collect that name before checking the retained pairs.
local parsedReply = []
foreach (i, key in replyKeys) parsedReply.append([key, replyValues[i]])
local heads = [parsedReply, [["x-extra", "1"], ["connection", "x-extra"], ["date", "today"]]]
function header_pairs(n, data) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local pairs = heads[(i + data.seed) & 1], extra = null, seen = {}
        foreach (pair in pairs)
            if (pair[0] == "connection") extra = pair[1]
        foreach (pair in pairs) {
            local name = pair[0], value = pair[1]
            if (name in hop || name == extra || name == "server") continue
            if (name in seen && name != "set-cookie") throw "repeated field"
            seen[name] <- true
            sum += name.len() + value.len() + 4
        }
    }
    return sum
}
// Security.apply sees both title-case application fields and lower-case
// upstream fields. Keep checking for duplicates after a reply goes private.
local policyHeads = [parsedReply, [["Content-Type", "application/json"], ["Cache-Control", "public"], ["Vary", "Origin"]]]
local privateFields = {cookie = true, authorization = true, ["www-authenticate"] = true}
function header_policy(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local cache = null, eligible = true
        foreach (pair in policyHeads[(i + data.seed) & 1]) {
            local name = pair[0].tolower()
            if (name == "cache-control") {
                if (cache != null) throw "duplicate Cache-Control"
                cache = pair
            }
            if (name == "set-cookie" || name in privateFields) eligible = false
        }
        if (eligible) sum += 1
        sum += cache[1].len()
    }
    return sum
}

// Call a module helper for each response. Neither argument is a constant
// inside the helper, and a late edit must invalidate an otherwise exact match.
local defaults = [
    ["X-Frame-Options", "DENY"],
    ["Content-Security-Policy", "default-src 'self'"],
    ["X-Content-Type-Options", "nosniff"],
    ["Referrer-Policy", "no-referrer"],
    ["Cross-Origin-Resource-Policy", "same-origin"],
    ["Cross-Origin-Opener-Policy", "same-origin"]
]
local complete = [["Cache-Control", "no-store"], ["Content-Type", "application/json"]]
foreach (row in defaults) complete.append(clone row)
local edited = complete.slice(0, -1)
edited.append(["Cross-Origin-Opener-Policy", "same-origin-allow-popups"])
local variants = [complete, edited, complete.slice(0, -1), complete]
local function matchRows(headers, start, pattern) {
    if (headers.len() - start < pattern.len()) return false
    foreach (i, expected in pattern) {
        local row = headers[start + i]
        if (typeof row != "array" || row.len() != 2 ||
            row[0] != expected[0] || row[1] != expected[1]) return false
    }
    return true
}

// Include the final CRLF and count limits before testing individual bytes.
local validField = function(s) {
    if (typeof s != "string") return false
    foreach (c in s) if ((c < 32 && c != 9) || c > 126) return false
    return true
}
local function checkFields(lines, limit, count) {
    if (!lines.len()) return 400
    if (lines.len() - 1 > count) return 431
    local size = 2
    foreach (line in lines) {
        size += line.len() + 2
        if (size > limit) return 431
        if (!validField(line)) return 400
    }
    return 0
}
local validators = {matches = matchRows, check = checkFields}
local request = ["GET /books/dune HTTP/1.1", "Host: localhost", "Accept:\tapplication/json", "Connection: keep-alive"]
local invalid = request.slice(0, -1)
invalid.append("X-Test: bad\x00value")
local requests = [request, invalid, request, invalid]
local budgets = [256, 256, 256, 84]
function header_defaults(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i)
        if (validators.matches(variants[(i + data.seed) & 3], 2, defaults)) ++sum
    return sum
}
function request_fields(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local j = (i + data.seed) & 3
        sum += validators.check(requests[j], budgets[j], 3)
    }
    return sum
}

// Security.apply builds a fresh set from upstream fields before adding defaults.
function header_presence(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local present = {}
        foreach (pair in policyHeads[(i + data.seed) & 1]) present[pair[0].tolower()] <- true
        foreach (pair in defaults)
            if (!(pair[0].tolower() in present)) sum += pair[1].len()
    }
    return sum
}

// A proxy receives fresh, mutable copies of upstream fields. Alternate
// public and private requests over the same source, then omit or repeat
// the cache directive. Read the edited value through the enclosing array.
local mimePair = ["Content-Type", "application/json"]
local sharedPair = ["Cache-Control", "public, max-age=60"]
local sharedReply = [mimePair, sharedPair]
local cacheReplies = [sharedReply, sharedReply, [mimePair],
    [mimePair, sharedPair, ["cache-control", "no-store"]]]
function cache_rewrite(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local j = (i + data.seed) & 3
        local headers = [], cache = null, duplicate = false
        foreach (pair in cacheReplies[j]) headers.append(clone pair)
        foreach (pair in headers) {
            if (pair[0].tolower() != "cache-control") continue
            if (cache != null) { duplicate = true; break }
            cache = pair
        }
        if (duplicate) { sum += 502; continue }
        if (cache == null) headers.append(["Cache-Control", "no-store"])
        else if (j & 1) cache[1] = "no-store"
        sum += headers[1][1].len()
    }
    return sum
}

// Security.inspect checks presence even for empty credential fields.
// Give every request a distinct weight so different decisions cannot cancel.
local cacheRequests = [
    { method = "GET", headers = {} },
    { method = "HEAD", headers = {} },
    { method = "GET", headers = { cookie = "" } },
    { method = "HEAD", headers = { authorization = "" } },
    { method = "GET", headers = { ["proxy-authorization"] = "Example" } },
    { method = "GET", headers = { accept = "application/json" } },
    { method = "POST", headers = {} },
    { method = "OPTIONS", headers = {} }
]
function cache_eligibility(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local j = (i + data.seed) & 7
        local req = cacheRequests[j], h = req.headers
        local cacheable = (req.method == "GET" || req.method == "HEAD") &&
            !("cookie" in h) && !("authorization" in h) && !("proxy-authorization" in h)
        if (cacheable) sum += 1 << j
    }
    return sum
}

// Eight fields in an eleven-field proxy reply match prepared pairs.
// Each caller can edit its copy without changing a later response.
local fieldTemplates = {}, wireFields = []
foreach (pair in complete) {
    local raw = pair.join(": ")
    fieldTemplates[raw] <- [pair[0].tolower(), pair[1]]
    wireFields.append(raw)
}
wireFields.insert(1, "Server-Timing: db;dur=1.110")
wireFields.append("Date: Tue, 15 Dec 2026 06:39:43 GMT").append("Content-Length: 36")
local function decodeField(raw) {
    if (raw in fieldTemplates) return clone fieldTemplates[raw]
    local colon = raw.find(":")
    return [raw.slice(0, colon).tolower(), raw.slice(colon + 1).strip(" \t")]
}
function header_templates(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local j = (i + data.seed) % wireFields.len()
        local pair = decodeField(wireFields[j])
        sum += (j + 1) * (pair[0].len() + pair[1].len())
        pair[1] = ""
    }
    return sum
}

// Security.inspect returns a seven-field record. Server.admit extends
// the same record after the call, forcing it to retain its identity.
local planPolicy = {maxAge = 60}
local function inspectPlan(policy, secure, cacheable) {
    return {policy = policy, secure = secure, origin = null, preflight = false,
            method = null, headers = [], cacheable = cacheable}
}
function request_plan(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local j = (i + data.seed) & 3
        local plan = inspectPlan(planPolicy, (j & 1) != 0, (j & 2) == 0)
        plan.handshake <- null
        plan.recheck <- null
        plan.choice <- null
        plan.bodyBytes <- j * 1024
        plan.handlerMs <- 250
        sum += plan.bodyBytes
        if (plan.secure) sum += plan.handlerMs
        if (plan.cacheable) sum += plan.policy.maxAge
    }
    return sum
}

// Squeeze copies limits from a captured configuration into each plan.
// Exercise sizes below, at and above the allowed request body length.
local admissionLimits = {bodyBytes = 2048, handlerMs = 250}
function admission_limits(n, data) {
    local sum = 0
    for (local i = 0; i < n; ++i) {
        local size = ((i + data.seed) & 3) * 1024
        local plan = inspectPlan(planPolicy, true, false)
        plan.bodyBytes <- admissionLimits.bodyBytes
        plan.handlerMs <- admissionLimits.handlerMs
        if (size > plan.bodyBytes) sum += 413
        else sum += plan.handlerMs
    }
    return sum
}

// Walk the same complete replies as header_block. Weight the length of
// each value by its position so a stale index or skipped line changes the sum.
function header_walk(n, data) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local buffer = replies[(i + data.seed) & 1]
        local end = buffer.find("\r\n\r\n", 2)
        if (end == null) continue
        local lines = buffer.slice(2, end).split("\r\n", 13)
        foreach (index, line in lines) {
            if (index == 0) continue
            local colon = line.find(":")
            sum += index * (line.len() - colon - 2)
        }
    }
    return sum
}
// Project each pair into a short-lived record with both text and metadata.
function header_record(n, data) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local slot = (i + data.seed) % 11
        local field = {name = replyKeys[slot], value = replyValues[slot], index = slot}
        if (field.name == "connection") continue
        sum += field.value.len() + field.index
    }
    return sum
}
// Rotate a small burst of opens and closes through a bounded counter.
local events = ["open", "open", "open", "close", "open", "close", "close", "close"]
function connection_counts(n, data) {
    local counts = {active = 0, accepted = 0, refused = 0}
    for (local i = 0; i < n; i++) {
        local event = events[(i + data.seed) & 7]
        if (event == "open") {
            if (counts.active == 2) ++counts.refused
            else {
                ++counts.active
                ++counts.accepted
            }
        } else if (counts.active > 0) --counts.active
    }
    return counts.accepted + counts.refused * 3 + counts.active
}
// Count the decimal payload and four-byte length of a PostgreSQL Bind
// parameter. The repeating range includes negative and four-digit IDs.
function parameter_bytes(n, data) {
    local sum = 0
    for (local i = 0; i < n; i++) {
        local id = ((i + data.seed) & 2047) - 128
        local text = id.tostring()
        sum += 4 + text.len()
    }
    return sum
}
local iterations = option_int("--iterations=", 200000)
local warmups = option_int("--warmups=", 5)
local seed = option_int("--seed=", 17)
local data = make_inputs(seed)
local cases = [
    ["route_balanced", route_balanced], ["route_skewed", route_skewed],
    ["pricing_events", pricing_events], ["filter_stream", filter_stream],
    ["records_64", records_64], ["records_4096", records_4096],
    ["word_count", word_count], ["graph_walk", graph_walk],
    ["header_lookup", header_lookup], ["header_filter", header_filter],
    ["header_bytes", header_bytes], ["header_bounds", header_bounds],
    ["header_lines", header_lines], ["header_record", header_record],
    ["connection_counts", connection_counts], ["header_block", header_block],
    ["parameter_bytes", parameter_bytes], ["header_walk", header_walk],
    ["header_pairs", header_pairs], ["header_policy", header_policy],
    ["header_defaults", header_defaults], ["request_fields", request_fields],
    ["header_end", header_end], ["header_presence", header_presence],
    ["request_plan", request_plan], ["admission_limits", admission_limits],
    ["cache_rewrite", cache_rewrite], ["cache_eligibility", cache_eligibility],
    ["header_templates", header_templates]
]
foreach (item in cases) {
    local warm = null
    for (local w = 0; w < warmups; w++) warm = item[1](iterations, data)
    local start = GLib.get_monotonic_time()
    local checksum = item[1](iterations, data)
    local elapsed = GLib.get_monotonic_time() - start
    if (warmups > 0 && checksum != warm) throw "[FAIL] unstable application checksum"
    local value = typeof checksum == "float" ? format("%.17g", checksum) : checksum.tostring()
    print(format("BENCH\t%s\t%d\t%.9f\t%s\n", item[0], iterations,
        elapsed.tofloat() / iterations, value))
}
