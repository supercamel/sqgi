class SubtreeScorer {
  constructor() { this.visits = 0; }
  score(seed, depth) {
    ++this.visits;
    if (depth === 0 || (seed & 7) === 0) return seed;
    const left = this.score((seed * 13 + 17) & 1023, depth - 1);
    const right = this.score((seed + left * 3 + 5) & 1023, depth - 1);
    return (left * 7 + right + seed) & 1023;
  }
}

function subtree_score_kernel(n) {
  const scorer = new SubtreeScorer();
  let total = 0;
  for (let i = 0; i < n; ++i) {
    const score = scorer.score((i * 19 + total) & 1023, 2 + (i & 1));
    total = (total + score + scorer.visits) & 0x3fffffff;
  }
  return total;
}
