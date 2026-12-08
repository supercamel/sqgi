function qsort_rec(arr, lo, hi) {
    if (lo >= hi) return
    local pivot = arr[(lo + hi) >> 1]
    local i = lo
    local j = hi
    while (i <= j) {
        while (arr[i] < pivot) i++
        while (arr[j] > pivot) j--
        if (i <= j) {
            local t = arr[i]
            arr[i] = arr[j]
            arr[j] = t
            i++
            j--
        }
    }
    if (lo < j) qsort_rec(arr, lo, j)
    if (i < hi) qsort_rec(arr, i, hi)
}

function quicksort_recursive_kernel(n) {
    local arr = array(16, 0)
    local total = 0
    for (local i = 0; i < n; i++) {
        local s = (i * 37 + 19) & 1023
        for (local k = 0; k < 16; k++) {
            s = (s * 73 + 41) & 1023
            arr[k] = s
        }
        qsort_rec(arr, 0, 15)
        total = (total + arr[0] + arr[7] * 3 + arr[15] * 7) & 0x3fffffff
    }
    return total
}
