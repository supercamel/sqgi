def pointer_chase_kernel(n):
    links = [0] * 32768
    seed = 17
    for j in range(1, len(links)):
        seed = (seed * 25173 + 13849) & 65535
        k = seed % j
        links[j] = links[k]
        links[k] = j
    pos = total = 0
    for i in range(n):
        for hop in range(8):
            pos = links[pos]
        total = (total + pos) & 0x3fffffff
    return total
