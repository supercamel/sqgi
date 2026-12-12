#pragma once

BENCH_NOINLINE Int path_normalize(Int n) {
    const std::string paths[] = {"/a/./b/../cat", "/usr//lib/./x", "/../../top/", "/tmp/../a/b/c"};
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        const auto &s = paths[i & 3];
        std::vector<std::string> parts;
        size_t start = 1;
        for (size_t j = 1; j <= s.size(); ++j) {
            if (j < s.size() && s[j] != '/') continue;
            std::string part = s.substr(start, j-start);
            start = j + 1;
            if (part == "..") {
                if (!parts.empty()) parts.pop_back();
            } else if (!part.empty() && part != ".") {
                parts.push_back(part);
            }
        }
        std::string path;
        for (const auto &part : parts) path += "/" + part;
        sum = (sum + Int(path.size()) * 31 + path.back()) & 0x3fffffff;
    }
    return sum;
}
