def word_freq_index_kernel(n):
    words = []
    for j in range(512):
        words.append("tag" + str((j * 37) % 193))
    corpus = " ".join(words) + " "
    counts = {}
    start = total = 0
    for i in range(n):
        stop = start
        while corpus[stop] != ' ':
            stop += 1
        word = corpus[start:stop]
        count = counts[word] + 1 if word in counts else 1
        counts[word] = count
        total = (total + count * len(word)) & 0x3fffffff
        start = stop + 1
        if start == len(corpus):
            start = 0
    return total
