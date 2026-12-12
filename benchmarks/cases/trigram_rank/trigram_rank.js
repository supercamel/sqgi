function trigram_rank_kernel(n) {
  const text = "the river turns and the road turns with it as the river runs under the road";
  const counts = Object.create(null);
  let cursor = 0, peak = 0, score = 0;
  for (let i = 0; i < n; ++i) {
    const gram = text.slice(cursor, cursor + 3);
    const count = gram in counts ? counts[gram] + 1 : 1;
    counts[gram] = count;
    if (count > peak) peak = count;
    score = (score + (peak - count) * (cursor + 1)) & 0x3fffffff;
    ++cursor;
    if (cursor + 2 === text.length) cursor = 0;
  }
  return score + Object.keys(counts).length * peak;
}
