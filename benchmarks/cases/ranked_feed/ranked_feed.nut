class FeedEntry {
    id = 0
    rank = 0
    column = "normal"
    constructor(serial) {
        this.id = serial
        this.rank = serial
        if ((serial & 1) != 0) this.column = "boost"
    }
}
function feed_compare(x, y) { return x.rank - y.rank }

function ranked_feed_kernel(n) {
    local weights = { normal = 11, boost = 17, label = "feed" }
    local items = [], total = 0
    for (local j = 0; j < 6; ++j) items.append(FeedEntry(j))
    for (local i = 0; i < n; ++i) {
        local row = items[(i + total) % 6]
        if ((i & 7) == 3) row.column = row.column == "normal" ? "boost" : "normal"
        row.rank = ((row.rank + weights[row.column] + i) & 127) * 8 + row.id
        items.sort(feed_compare)
        total = (total + row.id + items[0].rank + items[4].rank * 3) & 65535
    }
    return total + items[2].rank * 7 + items[5].id
}
