function field_copies_kernel(n) {
    const cache = {id: [1, 4], title: [2, 16], year: [3, 2]};
    const names = ['id', 'year', 'title', 'other'];
    let total = 0;
    for (let i = 0; i < n; ++i) {
        if ((i & 31) === 0) cache.title = [2, 8 + (i & 63)];
        const key = names[i & 3];
        const field = key in cache ? cache[key].slice() : [0, 1];
        field[1] += i & 7;
        total = (total * 31 + field[0] + field[1] * 3 + cache.title[1]) & 65535;
    }
    return total;
}
