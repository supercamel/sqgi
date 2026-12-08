#pragma once

BENCH_NOINLINE Int string_split_join(Int n) {
    static const std::string rows[4] = {
        "alpha,beta,gamma,delta,epsilon,zeta",
        "one,two,three,four,five,six,seven",
        "red,green,blue,cyan,magenta,yellow",
        "north,south,east,west,up,down"
    };
    Int total = 0;
    for (Int i = 0; i < n; ++i) {
        const std::string &row = rows[i & 3];
        std::vector<std::string> parts;
        std::size_t start = 0;
        while (true) {
            std::size_t comma = row.find(',', start);
            if (comma == std::string::npos) {
                parts.push_back(row.substr(start));
                break;
            }
            parts.push_back(row.substr(start, comma - start));
            start = comma + 1;
        }
        std::string joined;
        for (std::size_t k = 0; k < parts.size(); ++k) {
            if (k > 0) joined.push_back('|');
            joined += parts[k];
        }
        total += static_cast<Int>(parts.size()) * 17 + static_cast<Int>(joined.size())
               + static_cast<unsigned char>(joined[0]) + static_cast<unsigned char>(joined.back());
    }
    return total;
}
