class SubtreeScorer:
    def __init__(self):
        self.visits = 0

    def score(self, seed, depth):
        self.visits += 1
        if depth == 0 or (seed & 7) == 0:
            return seed
        left = self.score((seed * 13 + 17) & 1023, depth - 1)
        right = self.score((seed + left * 3 + 5) & 1023, depth - 1)
        return (left * 7 + right + seed) & 1023


def subtree_score_kernel(n):
    scorer = SubtreeScorer()
    total = 0
    for i in range(n):
        score = scorer.score((i * 19 + total) & 1023, 2 + (i & 1))
        total = (total + score + scorer.visits) & 0x3fffffff
    return total
