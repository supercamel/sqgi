class SliceJob:
    def __init__(self, k):
        self.id = k
        self.left = 1 + (k & 3)
        self.next = None


class SliceQueue:
    def __init__(self):
        self.head = self.tail = SliceJob(1)
        for k in range(2, 14):
            self.tail.next = SliceJob(k)
            self.tail = self.tail.next

    def step(self, cost):
        job = self.head
        job.left -= cost
        if job.left <= 0:
            self.head = job.next
            job.next = None
            self.tail.next = job
            self.tail = job
            job.left = 3 + (job.id & 7)
        return job.id * 31 + self.head.left


def share_slices(queue, n):
    total = 0
    for i in range(n):
        total = (total + queue.step(1 + (i & 3))) & 0x3fffffff
    return total


def job_splice_kernel(n):
    queue = SliceQueue()
    score = share_slices(queue, n)
    job = queue.head
    for k in range(1, 14):
        score += k * (job.id + 17 * job.left)
        job = job.next
    if job is not None:
        raise ValueError("queue length")
    return score + queue.tail.id
