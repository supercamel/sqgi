function word_freq_index_kernel(n) {
    local words = []
    for (local j = 0; j < 512; j++) {
        words.append("tag" + ((j * 37) % 193).tostring())
    }
    local corpus = words.join(" ") + " "
    local counts = {}
    local start = 0
    local sum = 0
    for (local i = 0; i < n; i++) {
        local stop = start
        while (corpus[stop] != 32) stop++
        local word = corpus.slice(start, stop)
        local count = (word in counts) ? counts[word] + 1 : 1
        counts[word] <- count
        sum = (sum + count * word.len()) & 0x3fffffff
        start = stop + 1
        if (start == corpus.len()) start = 0
    }
    return sum
}
