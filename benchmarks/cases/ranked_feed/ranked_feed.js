class FeedEntry {
    constructor(serial) {
        this.id = serial;
        this.rank = serial;
        this.column = (serial & 1) ? 'boost' : 'normal';
    }
}
function feed_compare(x, y) { return x.rank - y.rank; }

function ranked_feed_kernel(n) {
    const weights = { normal: 11, boost: 17, label: 'feed' };
    const items = [];
    let total = 0;
    for (let j = 0; j < 6; ++j) items.push(new FeedEntry(j));
    for (let i = 0; i < n; ++i) {
        const row = items[(i + total) % 6];
        if ((i & 7) === 3) row.column = row.column === 'normal' ? 'boost' : 'normal';
        row.rank = ((row.rank + weights[row.column] + i) & 127) * 8 + row.id;
        items.sort(feed_compare);
        total = (total + row.id + items[0].rank + items[4].rank * 3) & 65535;
    }
    return total + items[2].rank * 7 + items[5].id;
}
