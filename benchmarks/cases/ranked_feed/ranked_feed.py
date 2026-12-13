from operator import attrgetter


class FeedEntry:
    def __init__(self, serial):
        self.id = self.rank = serial
        self.column = 'boost' if serial & 1 else 'normal'


def ranked_feed_kernel(n):
    weights = dict(normal=11, boost=17, label='feed')
    items = [FeedEntry(j) for j in range(6)]
    rank = attrgetter('rank')
    total = 0
    for i in range(n):
        row = items[(i + total) % 6]
        if i & 7 == 3:
            row.column = 'boost' if row.column == 'normal' else 'normal'
        row.rank = ((row.rank + weights[row.column] + i) & 127) * 8 + row.id
        items.sort(key=rank)
        total = (total + row.id + items[0].rank + items[4].rank * 3) & 65535
    return total + items[2].rank * 7 + items[5].id
