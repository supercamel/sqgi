// Track the most common overlapping three-byte window while streaming.
function trigram_rank_kernel(n) {
    local text = "the river turns and the road turns with it as the river runs under the road"
    local counts = {}
    local cursor = 0, peak = 0, score = 0
    for (local i = 0; i < n; ++i) {
        local gram = text.slice(cursor, cursor + 3)
        local count = gram in counts ? counts[gram] + 1 : 1
        counts[gram] <- count
        if (count > peak) peak = count
        score = (score + (peak - count) * (cursor + 1)) & 0x3fffffff
        cursor += 1
        if (cursor + 2 == text.len()) cursor = 0
    }
    return score + counts.len() * peak
}
