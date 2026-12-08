class OoScoreItem {
    id = 0
    score = 0
    constructor(id, score) {
        this.id = id
        this.score = score
    }
}

function oo_score_cmp(a, b) {
    if (a.score != b.score) return a.score < b.score ? -1 : 1
    return a.id < b.id ? -1 : (a.id > b.id ? 1 : 0)
}

function array_sort_objects_kernel(n) {
    local items = []
    for (local k = 0; k < 12; k++) {
        items.append(OoScoreItem(k, (k * 37 + 11) & 255))
    }
    local total = 0
    for (local i = 0; i < n; i++) {
        for (local k = 0; k < 3; k++) {
            local item = items[(i + k * 4) % 12]
            item.score = (item.score * 5 + i + k * 13 + 7) & 255
        }
        items.sort(oo_score_cmp)
        total = (total + items[0].score + items[5].id * 7 + items[11].score * 3) & 0x3fffffff
    }
    return total
}
