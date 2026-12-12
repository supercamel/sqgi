def timer_heap_kernel(n):
    heap = []
    for j in range(128):
        heap.append(j)
    total = 0
    for i in range(n):
        first = heap[0]
        timer = first & 127
        due = first + (1 + ((timer * 11 + i) & 63)) * 128
        p = 0
        while 2 * p + 1 < 128:
            child = 2 * p + 1
            if child + 1 < 128 and heap[child+1] < heap[child]:
                child += 1
            if due <= heap[child]:
                break
            heap[p] = heap[child]
            p = child
        heap[p] = due
        total = (total + first) & 0x3fffffff
    return total
