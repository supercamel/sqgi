def dynamic_key_get_set_kernel(n):
    keys, state = ['a', 'b', 'c', 'd'], dict(a=1, b=2, c=3, d=4)
    acc = 0
    for i in range(n):
        key, next_key = keys[i % 4], keys[(i + 1) % 4]
        current = state[key]
        next_value = (current + i * 3 + 7) % 1000003
        state[key] = next_value
        acc = (acc + state[next_key] + next_value) % 1000003
    return acc + state['a'] * 3 + state['b'] * 5 + state['c'] * 7 + state['d'] * 11
