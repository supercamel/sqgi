#pragma once

BENCH_NOINLINE Int wire_fields(Int n) {
    const std::string packets[] = {{"id\0\x00\x2a",5}, {"year\0\x07\xad",7},
                                   {"tag\0\xff\x00",6}, {"size\0\x00\x01",7}};
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const auto &data = packets[(i + (total >> 4)) & 3];
        auto pos = data.find('\0');
        const auto name = data.substr(0, pos++);
        const Int value = (static_cast<unsigned char>(data[pos]) << 8)
                        | static_cast<unsigned char>(data[pos+1]);
        pos += 2;
        total = (total * 31 + name[0] * 3 + name.size() + value + pos) & 65535;
    }
    return total;
}
