class HotPage:
    def __init__(self, k):
        self.count = k

    def touch(self, i):
        self.count = (self.count + i) & 65535
        return self.count


class PageCache:
    def __init__(self):
        self.front = HotPage(7)
        self.middle = HotPage(13)
        self.back = HotPage(29)
        self.bookmark = self.middle

    def hit(self, i):
        key = (i ^ (i >> 3)) & 7
        if key >= 4:
            page = self.back
            self.back = self.middle
            self.middle = self.front
            self.front = page
        elif key >= 2:
            page = self.middle
            self.middle = self.front
            self.front = page
        value = self.front.touch(key + 1)
        if key == 0:
            self.bookmark = self.back
        return value + self.bookmark.count


def visit_pages(cache, n):
    score = 0
    for i in range(n):
        score = (score + cache.hit(i)) & 0x3fffffff
    return score


def hot_pages_kernel(n):
    cache = PageCache()
    score = visit_pages(cache, n)
    return score + cache.front.count + 3 * cache.middle.count + 5 * cache.back.count + 7 * cache.bookmark.count
