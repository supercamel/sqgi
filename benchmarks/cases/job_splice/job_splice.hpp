#pragma once

namespace job_splice_workload {
struct Job {
    Int id, left;
    Job *next;
};

struct Queue {
    std::array<Job, 13> jobs{};
    Job *head, *tail;

    Queue() {
        head = &jobs[0];
        tail = &jobs[12];
        for (Int k = 1; k <= 13; ++k)
            jobs[k - 1] = {k, 1 + (k & 3), k < 13 ? &jobs[k] : nullptr};
    }

    Int step(Int cost) {
        Job *job = head;
        job->left -= cost;
        if (job->left <= 0) {
            head = job->next;
            job->next = nullptr;
            tail->next = job;
            tail = job;
            job->left = 3 + (job->id & 7);
        }
        return job->id * 31 + head->left;
    }
};

inline Int share_slices(Queue &queue, Int n) {
    Int total = 0;
    for (Int i = 0; i < n; ++i)
        total = (total + queue.step(1 + (i & 3))) & 0x3fffffff;
    return total;
}
}

BENCH_NOINLINE Int job_splice(Int n) {
    using namespace job_splice_workload;
    Queue queue;
    Int score = share_slices(queue, n);
    Job *job = queue.head;
    for (Int k = 1; k <= 13; ++k) {
        if (!job) return -1;
        score += k * (job->id + 17 * job->left);
        job = job->next;
    }
    if (job) return -1;
    return score + queue.tail->id;
}
