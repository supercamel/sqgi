class OoScoreItem:
    def __init__(self, item_id, score):
        self.id = item_id
        self.score = score


def array_sort_objects_kernel(n):
    items = [OoScoreItem(k, (k * 37 + 11) & 255) for k in range(12)]
    total = 0
    for i in range(n):
        for k in range(3):
            item = items[(i + k * 4) % 12]
            item.score = (item.score * 5 + i + k * 13 + 7) & 255
        items.sort(key=lambda it: (it.score, it.id))
        total = (total + items[0].score + items[5].id * 7 + items[11].score * 3) & 0x3fffffff
    return total
