def trigram_rank_kernel(n):
    text = "the river turns and the road turns with it as the river runs under the road"
    counts = {}
    cursor = peak = score = 0
    for _ in range(n):
        gram = text[cursor:cursor + 3]
        count = counts.get(gram, 0) + 1
        counts[gram] = count
        if count > peak:
            peak = count
        score = (score + (peak - count) * (cursor + 1)) & 0x3fffffff
        cursor += 1
        if cursor + 2 == len(text):
            cursor = 0
    return score + len(counts) * peak
