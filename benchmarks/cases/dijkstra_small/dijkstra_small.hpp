inline Int dijkstra_small(Int n) {
    constexpr Int V = 16, INF = 1000000;
    Int dist[16], vis[16];
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        Int src = i & 15;
        for (Int v = 0; v < V; v++) { dist[v] = INF; vis[v] = 0; }
        dist[src] = 0;
        for (Int step = 0; step < V; step++) {
            Int u = -1, best = INF;
            for (Int v = 0; v < V; v++) {
                if (vis[v] == 0 && dist[v] < best) { best = dist[v]; u = v; }
            }
            if (u < 0) break;
            vis[u] = 1;
            Int e1 = (u + 1) & 15, w1 = ((u * 3 + i) & 7) + 1;
            if (best + w1 < dist[e1]) dist[e1] = best + w1;
            Int e2 = (u + 3) & 15, w2 = ((u * 5 + 2) & 7) + 2;
            if (best + w2 < dist[e2]) dist[e2] = best + w2;
            Int e3 = (u * 2 + 1) & 15, w3 = ((u * 7 + 4) & 7) + 1;
            if (best + w3 < dist[e3]) dist[e3] = best + w3;
        }
        for (Int v = 0; v < V; v++) total += dist[v];
    }
    return total;
}
