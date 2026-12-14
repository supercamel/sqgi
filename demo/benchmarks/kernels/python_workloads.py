#!/usr/bin/env python3
"""Pure CPython counterparts; standard lists, no NumPy/JIT dependencies."""
import json, math, sys, time, statistics

def op_geometry(b, n, pattern):
    a = b[0]
    o = b[1]
    for i in range(n):
        o[3 * i] = a[3 * i] * 1.5 + 2
        o[3 * i + 1] = a[3 * i + 1] * 1.5 - 1
        o[3 * i + 2] = a[3 * i + 2] * 1.5 + 0.5
    return 0

def op_sum(b, n, pattern):
    a = b[0]
    s = 0.0
    for i in range(n):
        s += a[i]
    return s
    return 0

def op_dot(b, n, pattern):
    a = b[0]
    s = 0.0
    c = b[1]
    for i in range(n):
        s += a[i] * c[i]
    return s
    return 0

def op_prefix(b, n, pattern):
    a = b[0]
    s = 0.0
    o = b[1]
    for i in range(n):
        s += a[i]
        o[i] = s
    return 0

def op_particles(b, n, pattern):
    a = b[0]
    for i in range(n):
        k = 5 * i
        if a[k + 4] != 0:
            x, y, vx, vy = a[k:k + 4]
            vy -= 9 * 0.125
            x += vx * 0.125
            y += vy * 0.125
            if x < 0:
                x = 0
                vx = -vx
            if x > 10:
                x = 10
                vx = -vx
            if y < 0:
                y = 0
                vy = -vy * 0.8
            a[k:k + 4] = (x, y, vx, vy)
    return 0

def op_image(b, n, pattern):
    a = b[0]
    o = b[1]
    for i in range(n):
        o[i] = 255 if min(255, max(0, a[i] + 16)) >= 128 else 0
    return 0

def op_matrix(b, n, pattern):
    a = b[0]
    c, o = b[1:]
    for r in range(n):
        for col in range(n):
            s = 0.0
            for k in range(n):
                s += a[r * 16 + k] * c[k * 16 + col]
            o[r * 16 + col] = s
    return 0

def op_routing(b, n, pattern):
    a = b[0]
    total = 0
    o = b[1]
    for i in range(n):
        hit = a[4 * i + 2] >= 4 and a[4 * i] <= 8 and (a[4 * i + 3] >= 4) and (a[4 * i + 1] <= 8)
        o[i] = int(hit)
        total += int(hit)
    return total
    return 0

def op_histogram(b, n, pattern):
    a = b[0]
    o = b[1]
    for i in range(16):
        o[i] = 0
    for i in range(n):
        o[int(a[i])] += 1
    return 0

def op_stencil(b, n, pattern):
    a = b[0]
    o = b[1]
    for i in range(n * n):
        o[i] = a[i]
    for r in range(1, n - 1):
        for c in range(1, n - 1):
            i = r * n + c
            o[i] = (a[i - 1] + a[i + 1] + a[i - n] + a[i + n]) * 0.25
    return 0

def op_astar(b, n, pattern):
    a = b[0]
    state, path = b[1:]
    goal = 0 if pattern == 'same' else 255
    for i in range(256):
        state[4 * i:4 * i + 4] = (1000000, 1000000, -1, 0)
        path[i] = -1
    if a[0] != 0 or a[goal] != 0:
        return -1

    def distance(i):
        return abs(i // 16 - goal // 16) + abs(i % 16 - goal % 16)
    state[0] = 0
    state[1] = distance(0)
    state[3] = 1
    while True:
        current = -1
        best = 1000000
        for i in range(256):
            if state[4 * i + 3] == 1 and state[4 * i + 1] < best:
                best = state[4 * i + 1]
                current = i
        if current == -1:
            return -1
        if current == goal:
            length = 0
            while current != -1:
                path[length] = current
                length += 1
                current = state[current * 4 + 2]
            return length
        state[current * 4 + 3] = 2
        row, col = divmod(current, 16)
        for dr, dc in [(-1, 0), (1, 0), (0, -1), (0, 1)]:
            r, c = (row + dr, col + dc)
            if 0 <= r < 16 and 0 <= c < 16:
                nxt = r * 16 + c
                if a[nxt] == 0 and state[nxt * 4 + 3] != 2:
                    candidate = state[current * 4] + 1
                    if candidate < state[nxt * 4]:
                        state[nxt * 4:nxt * 4 + 4] = (candidate, candidate + distance(nxt), current, 1)
    return 0

def op_span_fill(b, n, pattern):
    dst = b[0]
    for i in range(3, 3 + n):
        dst[i] = -23
    return 0

def op_span_copy(b, n, pattern):
    src, dst = b
    for i in range(n):
        dst[i + 5] = src[i + 2]
    return 0

def op_bucket_walk(b, n, pattern):
    head, links, samples, queries, hits = b
    total = 0
    for i in range(n):
        y, x = divmod(queries[i], 128)
        found = 0
        for row in range(y // 8 - 1, y // 8 + 2):
            for col in range(x // 8 - 1, x // 8 + 2):
                if not (0 <= row < 16 and 0 <= col < 16):
                    continue
                j = head[16 * row + col]
                while j >= 0:
                    py, px = divmod(samples[j], 128)
                    dx, dy = px - x, py - y
                    if dx * dx + dy * dy <= 9:
                        found += 1
                    j = links[j]
        hits[i] = found
        total += found
    return total

def op_polygon_probe(b, n, pattern):
    vertices, points, out = b
    inside = 0
    for i in range(n):
        x, y = points[2 * i], points[2 * i + 1]
        ax, ay = vertices[12], vertices[13]
        best, odd = math.inf, False
        for j in range(0, 14, 2):
            bx, by = vertices[j], vertices[j + 1]
            dx, dy = bx - ax, by - ay
            if (ay > y) != (by > y) and x < ax + (y - ay) * dx / dy:
                odd = not odd
            length = dx * dx + dy * dy
            t = ((x - ax) * dx + (y - ay) * dy) / length if length else 0.0
            t = max(0.0, min(1.0, t))
            ex, ey = x - (ax + t * dx), y - (ay + t * dy)
            best = min(best, ex * ex + ey * ey)
            ax, ay = bx, by
        if odd or best == 0:
            inside += 1
        out[i] = -best if odd and best > 0 else best
    return inside

def op_grid_cost(b, n, pattern):
    toll, cost = b
    for y in range(n):
        for x in range(n):
            i = y * n + x
            best = 0 if i == 0 else -1
            if x > 0:
                best = cost[i - 1]
            if y > 0 and cost[i - n] >= 0 and (best < 0 or cost[i - n] < best):
                best = cost[i - n]
            cost[i] = best + toll[i] if best >= 0 and toll[i] > 0 else -1
    return 0

def op_masked_sum(b, n, pattern):
    mask, values = b
    total = 0.0
    for i in range(n):
        if mask[i]:
            total += values[i]
    return total

def op_wide_filter(b, n, pattern):
    samples, state = b
    for frame in range(n):
        for j in range(32):
            state[j] = 0.5 * state[j] + samples[frame * 32 + j]
    energy = 0.0
    for value in state:
        energy += value * value
    return energy

OPERATIONS = {
    'geometry': op_geometry, 'sum': op_sum, 'dot': op_dot, 'prefix': op_prefix,
    'particles': op_particles, 'image': op_image, 'matrix': op_matrix,
    'routing': op_routing, 'histogram': op_histogram, 'stencil': op_stencil,
    'astar': op_astar, 'span_fill': op_span_fill, 'span_copy': op_span_copy,
    'bucket_walk': op_bucket_walk, 'polygon_probe': op_polygon_probe,
    'grid_cost': op_grid_cost, 'masked_sum': op_masked_sum, 'wide_filter': op_wide_filter,
}

sink=None
def measure(invoke,reset=lambda:None):
    global sink
    def batch(n):
        global sink
        reset();start=time.perf_counter_ns()
        for _ in range(n):sink=invoke()
        return time.perf_counter_ns()-start
    reps=1
    while reps<100000:
        if batch(reps)>=5_000_000:break
        reps=min(100000,reps*2)
    start=time.perf_counter_ns()
    while time.perf_counter_ns()-start<100_000_000:batch(reps)
    samples=sorted(batch(reps)/reps for _ in range(9))
    return dict(ns=statistics.median(samples),min_ns=samples[0],max_ns=samples[-1],repetitions=reps,samples_ns=samples)

def arithmetic(n):
    s=0
    for i in range(n):s+=i*2
    return s

def float_arithmetic(n):
    s=0.5
    for i in range(n):s+=i*0.5
    return s

def float_recurrence(n):
    s=0.5
    for i in range(n):s=s*0.9999+0.125
    return s

def branches(n):
    s=0
    for i in range(n):
        if i<500000:s+=i
        else:s-=i
    return s

def kernel_calls(n):
    def twice(x):return x*2
    s=0
    for i in range(n):s+=twice(i)
    return s

def main():
    cases=[]
    for test in json.load(open(sys.argv[1]))['cases']:
        buffers=[];op=OPERATIONS[test['workload']]
        def reset():buffers[:]=[list(b) for b in test['initial']]
        def invoke():return op(buffers,test['size'],test['pattern'])
        reset();assert invoke()==test['result'],test
        assert buffers==test['expected'],(test['workload'],test['size'],test['pattern'],'single output')
        reset()
        for _ in range(test['repetitions']):invoke()
        assert buffers==test['repeated_expected'],(test['workload'],test['size'],test['pattern'],'repeated output')
        cases.append(dict(workload=test['workload'],size=test['size'],pattern=test['pattern'],**measure(invoke,reset)))
    ordinary = [] if '--kernels-only' in sys.argv[2:] else [arithmetic,float_arithmetic,float_recurrence,branches,kernel_calls]
    for fn in ordinary:
        n=1000000;expected=fn(n);timing=measure(lambda:fn(n));assert sink==expected
        timing['ns']/=n
        cases.append(dict(workload='ordinary/'+fn.__name__,size=n,pattern='',result=expected,**timing))
    print(json.dumps(dict(runtime='python',version=sys.version,clock='monotonic wall',storage='Python lists; arbitrary-precision ints',cases=cases)))
if __name__=='__main__':main()
