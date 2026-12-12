#pragma once

BENCH_NOINLINE Int word_freq_index(Int n) {
    std::vector<std::string> words;
    for (Int j = 0; j < 512; ++j) words.push_back("tag" + std::to_string((j * 37) % 193));
    std::string corpus;
    for (const auto &word : words) corpus += word + " ";
    std::unordered_map<std::string, Int> counts;
    size_t start = 0;
    Int sum = 0;
    for (Int i = 0; i < n; ++i) {
        size_t stop = start;
        while (corpus[stop] != ' ') ++stop;
        std::string word = corpus.substr(start, stop - start);
        Int count = ++counts[word];
        sum = (sum + count * Int(word.size())) & 0x3fffffff;
        start = stop + 1;
        if (start == corpus.size()) start = 0;
    }
    return sum;
}
