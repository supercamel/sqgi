function dijkstra_small_kernel(n) {
    local V = 16
    local INF = 1000000
    local dist = array(16, 0)
    local vis = array(16, 0)
    local total = 0
    for (local i = 0; i < n; i++) {
        local src = i & 15
        for (local v = 0; v < V; v++) {
            dist[v] = INF
            vis[v] = 0
        }
        dist[src] = 0
        for (local step = 0; step < V; step++) {
            local u = -1
            local best = INF
            for (local v = 0; v < V; v++) {
                if (vis[v] == 0 && dist[v] < best) {
                    best = dist[v]
                    u = v
                }
            }
            if (u < 0) break
            vis[u] = 1
            // 3 deterministic outgoing edges per vertex
            local e1 = (u + 1) & 15
            local w1 = ((u * 3 + i) & 7) + 1
            if (best + w1 < dist[e1]) dist[e1] = best + w1
            local e2 = (u + 3) & 15
            local w2 = ((u * 5 + 2) & 7) + 2
            if (best + w2 < dist[e2]) dist[e2] = best + w2
            local e3 = (u * 2 + 1) & 15
            local w3 = ((u * 7 + 4) & 7) + 1
            if (best + w3 < dist[e3]) dist[e3] = best + w3
        }
        for (local v = 0; v < V; v++) total += dist[v]
    }
    return total
}
