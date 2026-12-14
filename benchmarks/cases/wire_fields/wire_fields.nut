// Read a NUL-terminated name followed by a big-endian unsigned value.
class WireFieldReader {
    data = null
    pos = 0
    end = 0
    function readName() {
        local bytes = data, i = pos, limit = end
        while (i < limit && bytes[i] != 0) ++i
        if (i >= limit) throw "missing terminator"
        local value = bytes.slice(pos, i)
        pos = i + 1
        return value
    }
    function readNumber(width) {
        if (width < 0 || width > end - pos) throw "truncated value"
        local n = 0
        for (local i = 0; i < width; i++) n = (n << 8) | data[pos++]
        return n
    }
}

function wire_fields_kernel(n) {
    local packets = ["id\0\x00\x2a", "year\0\x07\xad", "tag\0\xff\x00", "size\0\x00\x01"]
    local reader = WireFieldReader(), total = 0
    for (local i = 0; i < n; ++i) {
        reader.data = packets[(i + (total >> 4)) & 3]
        reader.end = reader.data.len()
        reader.pos = 0
        local name = reader.readName(), value = reader.readNumber(2)
        total = (total * 31 + name[0] * 3 + name.len() + value + reader.pos) & 65535
    }
    return total
}
