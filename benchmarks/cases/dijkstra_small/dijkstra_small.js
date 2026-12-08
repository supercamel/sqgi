function dijkstra_small_kernel(n) {
  const V = 16, INF = 1000000;
  const dist = new Array(16).fill(0);
  const vis = new Array(16).fill(0);
  let total = 0;
  for (let i = 0; i < n; i++) {
    const src = i & 15;
    for (let v = 0; v < V; v++) { dist[v] = INF; vis[v] = 0; }
    dist[src] = 0;
    for (let step = 0; step < V; step++) {
      let u = -1, best = INF;
      for (let v = 0; v < V; v++) {
        if (vis[v] === 0 && dist[v] < best) { best = dist[v]; u = v; }
      }
      if (u < 0) break;
      vis[u] = 1;
      const e1 = (u + 1) & 15, w1 = ((u * 3 + i) & 7) + 1;
      if (best + w1 < dist[e1]) dist[e1] = best + w1;
      const e2 = (u + 3) & 15, w2 = ((u * 5 + 2) & 7) + 2;
      if (best + w2 < dist[e2]) dist[e2] = best + w2;
      const e3 = (u * 2 + 1) & 15, w3 = ((u * 7 + 4) & 7) + 1;
      if (best + w3 < dist[e3]) dist[e3] = best + w3;
    }
    for (let v = 0; v < V; v++) total += dist[v];
  }
  return total;
}
