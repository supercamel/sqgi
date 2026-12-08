def qsort_rec(arr, lo, hi):
    if lo >= hi:
        return
    pivot = arr[(lo + hi) >> 1]
    i = lo
    j = hi
    while i <= j:
        while arr[i] < pivot:
            i += 1
        while arr[j] > pivot:
            j -= 1
        if i <= j:
            arr[i], arr[j] = arr[j], arr[i]
            i += 1
            j -= 1
    if lo < j:
        qsort_rec(arr, lo, j)
    if i < hi:
        qsort_rec(arr, i, hi)


def quicksort_recursive_kernel(n):
    arr = [0] * 16
    total = 0
    for i in range(n):
        s = (i * 37 + 19) & 1023
        for k in range(16):
            s = (s * 73 + 41) & 1023
            arr[k] = s
        qsort_rec(arr, 0, 15)
        total = (total + arr[0] + arr[7] * 3 + arr[15] * 7) & 0x3fffffff
    return total
