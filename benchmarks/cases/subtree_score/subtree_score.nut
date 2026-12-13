class SubtreeScorer {
    visits = 0
    function score(seed, depth) {
        this.visits = this.visits + 1
        if (depth == 0 || (seed & 7) == 0) return seed
        local left = this.score((seed * 13 + 17) & 1023, depth - 1)
        local right = this.score((seed + left * 3 + 5) & 1023, depth - 1)
        return (left * 7 + right + seed) & 1023
    }
}

function subtree_score_kernel(n) {
    local scorer = SubtreeScorer()
    local total = 0
    for (local i = 0; i < n; ++i) {
        local score = scorer.score((i * 19 + total) & 1023, 2 + (i & 1))
        total = (total + score + scorer.visits) & 0x3fffffff
    }
    return total
}
