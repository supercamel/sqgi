function wire_fields_kernel(n) {
    const packets = ["id\0\x00\x2a", "year\0\x07\xad", "tag\0\xff\x00", "size\0\x00\x01"];
    let total = 0;
    for (let i = 0; i < n; ++i) {
        const data = packets[(i + (total >> 4)) & 3];
        let pos = data.indexOf('\0');
        const name = data.slice(0, pos++);
        const value = (data.charCodeAt(pos++) << 8) | data.charCodeAt(pos++);
        total = (total * 31 + name.charCodeAt(0) * 3 + name.length + value + pos) & 65535;
    }
    return total;
}
