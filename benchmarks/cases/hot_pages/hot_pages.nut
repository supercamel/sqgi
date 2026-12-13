// Promote a page on a hit. A separate bookmark still aliases the same page.
class HotPage {
    count = 0
    constructor(k) { this.count = k }
    function touch(i) {
        this.count = (this.count + i) & 65535
        return this.count
    }
}

class PageCache {
    front = null
    middle = null
    back = null
    bookmark = null
    constructor() {
        this.front = HotPage(7)
        this.middle = HotPage(13)
        this.back = HotPage(29)
        this.bookmark = this.middle
    }
    function hit(i) {
        local key = (i ^ (i >> 3)) & 7
        if (key >= 4) {
            local page = this.back
            this.back = this.middle
            this.middle = this.front
            this.front = page
        } else if (key >= 2) {
            local page = this.middle
            this.middle = this.front
            this.front = page
        }
        local value = this.front.touch(key + 1)
        if (key == 0) this.bookmark = this.back
        return value + this.bookmark.count
    }
}

function visit_pages(cache, n) {
    local score = 0
    for (local i = 0; i < n; ++i)
        score = (score + cache.hit(i)) & 0x3fffffff
    return score
}

function hot_pages_kernel(n) {
    local cache = PageCache()
    local score = visit_pages(cache, n)
    return score + cache.front.count + 3 * cache.middle.count + 5 * cache.back.count + 7 * cache.bookmark.count
}
