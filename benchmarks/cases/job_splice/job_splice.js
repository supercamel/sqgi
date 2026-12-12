class SliceJob {
  constructor(k) {
    this.id = k;
    this.left = 1 + (k & 3);
    this.next = null;
  }
}
class SliceQueue {
  constructor() {
    this.head = new SliceJob(1);
    this.tail = this.head;
    for (let k = 2; k <= 13; ++k) {
      this.tail.next = new SliceJob(k);
      this.tail = this.tail.next;
    }
  }
  step(cost) {
    const job = this.head;
    job.left -= cost;
    if (job.left <= 0) {
      this.head = job.next;
      job.next = null;
      this.tail.next = job;
      this.tail = job;
      job.left = 3 + (job.id & 7);
    }
    return job.id * 31 + this.head.left;
  }
}

function shareSlices(queue, n) {
  let total = 0;
  for (let i = 0; i < n; ++i)
    total = (total + queue.step(1 + (i & 3))) & 0x3fffffff;
  return total;
}

function job_splice_kernel(n) {
  const queue = new SliceQueue();
  let score = shareSlices(queue, n);
  let job = queue.head;
  for (let k = 1; k <= 13; ++k) {
    score += k * (job.id + 17 * job.left);
    job = job.next;
  }
  if (job !== null) throw new Error("queue length");
  return score + queue.tail.id;
}
