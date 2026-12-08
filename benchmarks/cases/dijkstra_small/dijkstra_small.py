def dijkstra_small_kernel(n):
    V = 16
    INF = 1000000
    dist = [0] * 16
    vis = [0] * 16
    total = 0
    for i in range(n):
        src = i & 15
        for v in range(V):
            dist[v] = INF
            vis[v] = 0
        dist[src] = 0
        for _ in range(V):
            u = -1
            best = INF
            for v in range(V):
                if vis[v] == 0 and dist[v] < best:
                    best = dist[v]
                    u = v
            if u < 0:
                break
            vis[u] = 1
            e1 = (u + 1) & 15
            w1 = ((u * 3 + i) & 7) + 1
            if best + w1 < dist[e1]:
                dist[e1] = best + w1
            e2 = (u + 3) & 15
            w2 = ((u * 5 + 2) & 7) + 2
            if best + w2 < dist[e2]:
                dist[e2] = best + w2
            e3 = (u * 2 + 1) & 15
            w3 = ((u * 7 + 4) & 7) + 1
            if best + w3 < dist[e3]:
                dist[e3] = best + w3
        for v in range(V):
            total += dist[v]
    return total
