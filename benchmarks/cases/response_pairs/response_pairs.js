function response_pairs_kernel(n) {
    const fields = [];
    let total = 0;
    for (let i = 0; i < n; ++i) {
        if ((i & 7) === 0) fields.length = 0;
        fields.push(['id', i & 255]);
        fields.push(['year', 1900 + (i & 127)]);
        const index = 2 * (i & 7);
        const a = fields[index], b = fields[index + 1];
        a[1] += 1;
        total = (total * 17 + a[0].length + a[1] * 7 + b[1] + fields[0][1]) & 65535;
    }
    return total + fields.length;
}
