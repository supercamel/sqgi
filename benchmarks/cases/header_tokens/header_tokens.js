function header_tokens_kernel(n) {
    const allowed = Array(127).fill(true);
    allowed[58] = false;
    function accepts(s) {
        for (let i = 0; i < s.length; ++i) {
            const c = s.charCodeAt(i);
            if (c < 33 || c > 126 || !allowed[c]) return false;
        }
        return true;
    }
    const names = ["Accept", "Host", "Bad Name", "Cache-Control", "X:Id", "\tA", "Date\0X", "X-Test"];
    let total = 0;
    for (let i = 0; i < n; ++i) {
        if ((i & 31) === 0) allowed[45] = !allowed[45];
        const name = names[(i * 5) & 7];
        total = (total * 33 + (accepts(name) ? name.length : 17) + (i & 3)) & 65535;
    }
    return total;
}
