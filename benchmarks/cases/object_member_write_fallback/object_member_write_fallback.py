def object_member_write_fallback_kernel(n):
    state = dict(active=[1, 2, 3], spare=[4, 5, 6], label='init')
    total = 0
    for i in range(n):
        previous = state['active']
        state['active'] = state['spare']
        state['spare'] = previous
        state['label'] = 'even' if i % 2 == 0 else 'odd'
        state['active'][i % 3] = (state['active'][i % 3] + i + len(state['label'])) % 997
        total = (total + state['active'][(i + 1) % 3] + state['spare'][(i + 2) % 3]) % 1000003
    return total + state['active'][0] * 3 + state['active'][1] * 5 + state['spare'][2] * 7 + len(state['label'])
