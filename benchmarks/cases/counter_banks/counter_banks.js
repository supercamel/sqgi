function counter_banks_kernel(n) {
    const left = { low: 5, mid: 11, high: 3, enabled: true };
    const right = { high: 7, mid: 19, low: 13, enabled: false };
    let active = left, other = right, total = 0;
    for (let i = 0; i < n; ++i) {
        if ((i & 15) === 7) {
            const previous = active;
            active = other;
            other = previous;
        }
        const sample = (i * 37 + total) & 255;
        const key = sample < 40 ? 'low' : (sample < 190 ? 'mid' : 'high');
        const delta = (sample & 7) + (active.enabled ? 2 : 1);
        const v = (active[key] += delta);
        total = (total + v * 5 + other[key]) & 65535;
    }
    return total + left.mid * 3 + right.high * 7 + active.low;
}
