#pragma once

BENCH_NOINLINE Int csv_quoted(Int n) {
    const std::string rows[] = {"17,\"red, blue\",9", "5,,alpha,2", "\"x\"\"y\",6,\"end\"", "8,\"\",,32,"};
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        const auto &s = rows[i & 3];
        bool quoted = false;
        Int field = 1;
        for (size_t j = 0; j < s.size(); ++j) {
            char c = s[j];
            if (c == '"') {
                if (quoted && j + 1 < s.size() && s[j+1] == '"') {
                    ++j;
                } else {
                    quoted = !quoted;
                    continue;
                }
            } else if (c == ',' && !quoted) {
                ++field;
                continue;
            }
            sum += field * c;
        }
        sum = (sum + field) & 0x3fffffff;
    }
    return sum;
}
