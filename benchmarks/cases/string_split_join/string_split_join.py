def string_split_join_kernel(n):
    rows = [
        'alpha,beta,gamma,delta,epsilon,zeta',
        'one,two,three,four,five,six,seven',
        'red,green,blue,cyan,magenta,yellow',
        'north,south,east,west,up,down',
    ]
    total = 0
    for i in range(n):
        parts = rows[i & 3].split(',')
        joined = '|'.join(parts)
        total += len(parts) * 17 + len(joined) + ord(joined[0]) + ord(joined[-1])
    return total
