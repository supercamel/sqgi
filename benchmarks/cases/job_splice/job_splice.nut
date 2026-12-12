// Move the current job to the tail once its time slice expires.
class SliceJob {
    id = 0
    left = 0
    next = null
    constructor(k) { this.id = k; this.left = 1 + (k & 3) }
}

class SliceQueue {
    head = null
    tail = null
    constructor() {
        this.head = SliceJob(1)
        this.tail = this.head
        for (local k = 2; k <= 13; ++k) {
            this.tail.next = SliceJob(k)
            this.tail = this.tail.next
        }
    }
    function step(cost) {
        local job = this.head
        job.left = job.left - cost
        if (job.left <= 0) {
            this.head = job.next
            job.next = null
            this.tail.next = job
            this.tail = job
            job.left = 3 + (job.id & 7)
        }
        return job.id * 31 + this.head.left
    }
}

function share_slices(queue, n) {
    local total = 0
    for (local i = 0; i < n; ++i)
        total = (total + queue.step(1 + (i & 3))) & 0x3fffffff
    return total
}

function job_splice_kernel(n) {
    local queue = SliceQueue()
    local score = share_slices(queue, n)
    local job = queue.head
    for (local k = 1; k <= 13; ++k) {
        score += k * (job.id + 17 * job.left)
        job = job.next
    }
    if (job != null) throw "queue length"
    return score + queue.tail.id
}
