function string_split_join_kernel(n) {
    local rows = [
        "alpha,beta,gamma,delta,epsilon,zeta",
        "one,two,three,four,five,six,seven",
        "red,green,blue,cyan,magenta,yellow",
        "north,south,east,west,up,down"
    ]
    local total = 0
    for (local i = 0; i < n; i++) {
        local parts = split(rows[i & 3], ",")
        local joined = parts.join("|")
        total += parts.len() * 17 + joined.len() + joined[0] + joined[joined.len() - 1]
    }
    return total
}
