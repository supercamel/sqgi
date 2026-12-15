#!/usr/bin/env python3
"""Pure-Python port of test/bench_application_workloads.nut; no native-array libraries."""
import sys
from time import perf_counter_ns


def make_inputs(seed):
    return dict(codes=[(i * 73 + seed * 19) % 1024 for i in range(4096)],
                words=["word_" + str((i * 37 + seed) % 257) for i in range(4096)],
                next=[(i * 109 + 89 + seed * 2) % 4096 for i in range(4096)],
                weights=[(i * 31 + seed) % 997 for i in range(4096)], seed=seed)


def route_step(acc, code, threshold):
    if code < threshold:
        delta = code * 3 + 11
    else:
        delta = code * 7 + 23
    return (acc + delta) % 1000003


def route_events(n, data, threshold):
    codes, acc = data['codes'], 17
    size = len(codes)
    for i in range(n):
        acc = route_step(acc, codes[i % size], threshold)
    return acc


def route_balanced(n, data):
    return route_events(n, data, 512)


def route_skewed(n, data):
    return route_events(n, data, 1000)


def price_event(price, quantity, category, cap):
    price = price * quantity
    if quantity == 0:
        return 0
    if category < 2:
        return price + 17
    if price > cap:
        price = cap
    return price + category * 3


def pricing_events(n, data):
    codes, total = data['codes'], 0
    size = len(codes)
    for i in range(n):
        code, quantity = codes[i % size], i % 11
        price = code + 19
        total = (total + price_event(price, quantity, code % 7, 4000) + price + quantity) % 1000003
    return total


def filter_step(previous, sample, mode):
    if mode < 3:
        return previous * 0.75 + sample * 0.25
    return previous * 0.5 + sample * 0.5


def filter_stream(n, data):
    codes, value, total = data['codes'], 0.5, 0.0
    size = len(codes)
    for i in range(n):
        value = filter_step(value, codes[i % size], i % 5)
        total += value * 0.0001
    return total + value


def record_updates(n, data, size):
    records = []
    for i in range(size):
        if i % 2 == 0:
            records.append(dict(balance=i % 97, count=0, weight=i % 7 + 1))
        else:
            records.append(dict(weight=i % 7 + 1, count=0, balance=i % 97))
    total, seed = 0, data['seed']
    for i in range(n):
        row = records[(i * 73 + seed) % size]
        row['balance'] = (row['balance'] + i % 31 + row['weight']) % 1009
        row['count'] += 1
        total = (total + row['balance'] * row['weight'] + row['count']) % 1000003
    return total


def records_64(n, data):
    return record_updates(n, data, 64)


def records_4096(n, data):
    return record_updates(n, data, 4096)


def word_count(n, data):
    words, counts, total = data['words'], {}, 0
    size = len(words)
    for i in range(n):
        key = words[i % size]
        if key in counts:
            counts[key] += 1
        else:
            counts[key] = 1
        total = (total + counts[key] * len(key)) % 1000003
    return total


def graph_walk(n, data):
    next_nodes, weights, cursor = data['next'], data['weights'], data['seed'] % 4096
    total = 0
    for _ in range(n):
        cursor = next_nodes[cursor]
        total = (total + weights[cursor]) % 1000003
    return total + cursor


HEADER_NAMES = ["host", "date", "connection", "content-type", "date", "x-request-id", "transfer-encoding", "cache-control"]
KNOWN_CODES = {"host": 1, "date": 2, "content-type": 4, "cache-control": 8}
HOP = {"connection", "transfer-encoding"}


def header_code(key):
    return KNOWN_CODES[key] if key in KNOWN_CODES else None


def header_lookup(n, data):
    total = 0
    for i in range(n):
        code = header_code(HEADER_NAMES[(i + data["seed"]) & 7])
        if code is not None:
            total += code
    return total


def header_filter(n, data):
    total, seen = 0, set()
    for i in range(n):
        if i & 7 == 0:
            seen = set()
        name = HEADER_NAMES[(i + data["seed"]) & 7]
        if name in HOP or name in seen:
            continue
        seen.add(name)
        total += len(name)
    return total


REPLY_KEYS = ["content-type", "content-length", "cache-control", "date", "vary", "x-request-id", "set-cookie", "server", "connection", "set-cookie", "x-content-type-options"]
REPLY_VALUES = ["application/json", "42", "no-store", "Mon, 14 Dec 2026 00:00:00 GMT", "Origin", "abc-001", "a=b", "example", "keep-alive", "b=c", "nosniff"]


def header_bytes(n, data):
    total, seen = 0, set()
    for i in range(n):
        if i % 11 == 0:
            seen = set()
        slot = (i + data["seed"]) % 11
        key = REPLY_KEYS[slot]
        if key in HOP or (key in seen and key != "set-cookie"):
            continue
        seen.add(key)
        total += len(key) + len(REPLY_VALUES[slot]) + 4
    return total


def header_bounds(n, data):
    total = 0
    for i in range(n):
        slot = (i + data["seed"]) % 11
        key, value = REPLY_KEYS[slot], REPLY_VALUES[slot]
        if len(key) > 16 or len(value) > 24:
            continue
        total += len(key) + len(value)
    return total


REPLY_BLOCK = "\r\n".join(k + ": " + v for k, v in zip(REPLY_KEYS, REPLY_VALUES))


def header_lines(n, data):
    total = 0
    for i in range(n):
        if i % 11 == 0:
            lines = REPLY_BLOCK.split("\r\n", 11)
        line = lines[(i + data["seed"]) % 11]
        colon = line.find(":")
        total += len(line) - colon - 2
    return total


REPLIES = [
    "..HTTP/1.1 200 OK\r\n" + REPLY_BLOCK + "\r\n\r\n{}",
    "..HTTP/1.1 204 No Content\r\nserver: example\r\n\r\n",
]


FRAGMENTS = [REPLIES[0], REPLIES[0][:-3], REPLIES[1], REPLIES[1][:-1]]


def header_end(n, data):
    total = 0
    for i in range(n):
        buffer = FRAGMENTS[(i + data["seed"]) & 3]
        end = buffer.find("\r\n\r\n", 2)
        if end >= 0:
            total += end + 4 - 2
    return total


def header_block(n, data):
    total = 0
    for i in range(n):
        buffer = REPLIES[(i + data["seed"]) & 1]
        end = buffer.find("\r\n\r\n", 2)
        if end < 0:
            continue
        lines = buffer[2:end].split("\r\n", 12)
        total += len(lines) + len(lines[0]) + len(lines[len(lines) - 1])
    return total


def header_walk(n, data):
    total = 0
    for i in range(n):
        buffer = REPLIES[(i + data["seed"]) & 1]
        end = buffer.find("\r\n\r\n", 2)
        if end < 0:
            continue
        lines = buffer[2:end].split("\r\n", 12)
        for index, line in enumerate(lines):
            if index == 0:
                continue
            colon = line.find(":")
            total += index * (len(line) - colon - 2)
    return total


HEADS = [
    [[key, REPLY_VALUES[i]] for i, key in enumerate(REPLY_KEYS)],
    [["x-extra", "1"], ["connection", "x-extra"], ["date", "today"]],
]


def header_pairs(n, data):
    total = 0
    for i in range(n):
        pairs = HEADS[(i + data["seed"]) & 1]
        extra, seen = None, set()
        for pair in pairs:
            if pair[0] == "connection":
                extra = pair[1]
        for name, value in pairs:
            if name in HOP or name == extra or name == "server":
                continue
            if name in seen and name != "set-cookie":
                raise ValueError("repeated field")
            seen.add(name)
            total += len(name) + len(value) + 4
    return total


POLICY_HEADS = [HEADS[0], [["Content-Type", "application/json"], ["Cache-Control", "public"], ["Vary", "Origin"]]]
PRIVATE_FIELDS = {"cookie", "authorization", "www-authenticate"}


def header_policy(n, data):
    total = 0
    for i in range(n):
        cache, eligible = None, True
        for pair in POLICY_HEADS[(i + data["seed"]) & 1]:
            name = pair[0].lower()
            if name == "cache-control":
                if cache is not None:
                    raise ValueError("duplicate Cache-Control")
                cache = pair
            if name == "set-cookie" or name in PRIVATE_FIELDS:
                eligible = False
        if eligible:
            total += 1
        total += len(cache[1])
    return total


DEFAULTS = [
    ["X-Frame-Options", "DENY"],
    ["Content-Security-Policy", "default-src 'self'"],
    ["X-Content-Type-Options", "nosniff"],
    ["Referrer-Policy", "no-referrer"],
    ["Cross-Origin-Resource-Policy", "same-origin"],
    ["Cross-Origin-Opener-Policy", "same-origin"]
]
COMPLETE = [["Cache-Control", "no-store"], ["Content-Type", "application/json"]] + [row[:] for row in DEFAULTS]
EDITED = COMPLETE[:-1] + [["Cross-Origin-Opener-Policy", "same-origin-allow-popups"]]
VARIANTS = [COMPLETE, EDITED, COMPLETE[:-1], COMPLETE]


def match_rows(headers, start, pattern):
    if len(headers) - start < len(pattern):
        return False
    for i, expected in enumerate(pattern):
        row = headers[start + i]
        if (not isinstance(row, list) or len(row) != 2 or
                row[0] != expected[0] or row[1] != expected[1]):
            return False
    return True


def valid_field(s):
    if not isinstance(s, str):
        return False
    for char in s:
        c = ord(char)
        if (c < 32 and c != 9) or c > 126:
            return False
    return True


def check_fields(lines, limit, count):
    if not lines:
        return 400
    if len(lines) - 1 > count:
        return 431
    size = 2
    for line in lines:
        size += len(line) + 2
        if size > limit:
            return 431
        if not valid_field(line):
            return 400
    return 0


REQUEST = ["GET /books/dune HTTP/1.1", "Host: localhost", "Accept:\tapplication/json", "Connection: keep-alive"]
INVALID = REQUEST[:-1] + ["X-Test: bad\x00value"]
REQUESTS = [REQUEST, INVALID, REQUEST, INVALID]
BUDGETS = [256, 256, 256, 84]


def header_defaults(n, data):
    total = 0
    for i in range(n):
        if match_rows(VARIANTS[(i + data["seed"]) & 3], 2, DEFAULTS):
            total += 1
    return total


def request_fields(n, data):
    total = 0
    for i in range(n):
        j = (i + data["seed"]) & 3
        total += check_fields(REQUESTS[j], BUDGETS[j], 3)
    return total


def header_presence(n, data):
    total = 0
    for i in range(n):
        present = set()
        for pair in POLICY_HEADS[(i + data["seed"]) & 1]:
            present.add(pair[0].lower())
        for pair in DEFAULTS:
            if pair[0].lower() not in present:
                total += len(pair[1])
    return total


MIME_PAIR = ["Content-Type", "application/json"]
SHARED_PAIR = ["Cache-Control", "public, max-age=60"]
SHARED_REPLY = [MIME_PAIR, SHARED_PAIR]
CACHE_REPLIES = [SHARED_REPLY, SHARED_REPLY, [MIME_PAIR],
                 [MIME_PAIR, SHARED_PAIR, ["cache-control", "no-store"]]]


def cache_rewrite(n, data):
    total = 0
    for i in range(n):
        j = (i + data["seed"]) & 3
        headers = []
        cache = None
        duplicate = False
        for pair in CACHE_REPLIES[j]:
            headers.append(pair.copy())
        for pair in headers:
            if pair[0].lower() != "cache-control":
                continue
            if cache is not None:
                duplicate = True
                break
            cache = pair
        if duplicate:
            total += 502
            continue
        if cache is None:
            headers.append(["Cache-Control", "no-store"])
        elif j & 1:
            cache[1] = "no-store"
        total += len(headers[1][1])
    return total


CACHE_REQUESTS = [
    {"method": "GET", "headers": {}},
    {"method": "HEAD", "headers": {}},
    {"method": "GET", "headers": {"cookie": ""}},
    {"method": "HEAD", "headers": {"authorization": ""}},
    {"method": "GET", "headers": {"proxy-authorization": "Example"}},
    {"method": "GET", "headers": {"accept": "application/json"}},
    {"method": "POST", "headers": {}},
    {"method": "OPTIONS", "headers": {}},
]


def cache_eligibility(n, data):
    total = 0
    for i in range(n):
        j = (i + data["seed"]) & 7
        req = CACHE_REQUESTS[j]
        h = req["headers"]
        cacheable = ((req["method"] == "GET" or req["method"] == "HEAD") and
                     "cookie" not in h and "authorization" not in h and "proxy-authorization" not in h)
        if cacheable:
            total += 1 << j
    return total


FIELD_TEMPLATES = {key + ": " + value: [key.lower(), value] for key, value in COMPLETE}
WIRE_FIELDS = list(FIELD_TEMPLATES)
WIRE_FIELDS.insert(1, "Server-Timing: db;dur=1.110")
WIRE_FIELDS.extend(["Date: Tue, 15 Dec 2026 06:39:43 GMT", "Content-Length: 36"])


def decode_field(raw):
    if raw in FIELD_TEMPLATES:
        return FIELD_TEMPLATES[raw][:]
    colon = raw.index(":")
    return [raw[:colon].lower(), raw[colon + 1:].strip(" \t")]


def header_templates(n, data):
    total = 0
    for i in range(n):
        j = (i + data["seed"]) % len(WIRE_FIELDS)
        pair = decode_field(WIRE_FIELDS[j])
        total += (j + 1) * (len(pair[0]) + len(pair[1]))
        pair[1] = ""
    return total


PLAN_POLICY = {"maxAge": 60}


def inspect_plan(policy, secure, cacheable):
    return {"policy": policy, "secure": secure, "origin": None, "preflight": False,
            "method": None, "headers": [], "cacheable": cacheable}


def request_plan(n, data):
    total = 0
    for i in range(n):
        j = (i + data["seed"]) & 3
        plan = inspect_plan(PLAN_POLICY, (j & 1) != 0, (j & 2) == 0)
        plan["handshake"] = None
        plan["recheck"] = None
        plan["choice"] = None
        plan["bodyBytes"] = j * 1024
        plan["handlerMs"] = 250
        total += plan["bodyBytes"]
        if plan["secure"]:
            total += plan["handlerMs"]
        if plan["cacheable"]:
            total += plan["policy"]["maxAge"]
    return total


ADMISSION_LIMITS = {"bodyBytes": 2048, "handlerMs": 250}


def admission_limits(n, data):
    total = 0
    for i in range(n):
        size = ((i + data["seed"]) & 3) * 1024
        plan = inspect_plan(PLAN_POLICY, True, False)
        plan["bodyBytes"] = ADMISSION_LIMITS["bodyBytes"]
        plan["handlerMs"] = ADMISSION_LIMITS["handlerMs"]
        if size > plan["bodyBytes"]:
            total += 413
        else:
            total += plan["handlerMs"]
    return total


def header_record(n, data):
    total = 0
    for i in range(n):
        slot = (i + data["seed"]) % 11
        field = {"name": REPLY_KEYS[slot], "value": REPLY_VALUES[slot], "index": slot}
        if field["name"] == "connection":
            continue
        total += len(field["value"]) + field["index"]
    return total


EVENTS = ["open", "open", "open", "close", "open", "close", "close", "close"]


def parameter_bytes(n, data):
    total = 0
    for i in range(n):
        identifier = ((i + data["seed"]) & 2047) - 128
        text = str(identifier)
        total += 4 + len(text)
    return total


def connection_counts(n, data):
    counts = {"active": 0, "accepted": 0, "refused": 0}
    for i in range(n):
        event = EVENTS[(i + data["seed"]) & 7]
        if event == "open":
            if counts["active"] == 2:
                counts["refused"] += 1
            else:
                counts["active"] += 1
                counts["accepted"] += 1
        elif counts["active"] > 0:
            counts["active"] -= 1
    return counts["accepted"] + counts["refused"] * 3 + counts["active"]


def main():
    iterations = int(sys.argv[1]) if len(sys.argv) > 1 else 200000
    warmups = int(sys.argv[2]) if len(sys.argv) > 2 else 5
    data = make_inputs(int(sys.argv[3]) if len(sys.argv) > 3 else 17)
    for fn in (route_balanced, route_skewed, pricing_events, filter_stream,
               records_64, records_4096, word_count, graph_walk,
               header_lookup, header_filter, header_bytes, header_bounds, header_lines,
               header_record, connection_counts, header_block, parameter_bytes, header_walk, header_pairs, header_policy,
               header_defaults, request_fields, header_end, header_presence, request_plan,
               admission_limits, cache_rewrite, cache_eligibility, header_templates):
        for _ in range(warmups):
            warm = fn(iterations, data)
        start = perf_counter_ns()
        checksum = fn(iterations, data)
        elapsed = perf_counter_ns() - start
        if warmups > 0 and checksum != warm:
            raise ValueError('unstable application checksum')
        print(f'BENCH\t{fn.__name__}\t{iterations}\t{elapsed / 1000 / iterations:.9f}\t{checksum}')


if __name__ == '__main__':
    main()
