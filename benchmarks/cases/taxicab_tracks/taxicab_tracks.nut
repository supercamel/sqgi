// Interleave location updates for 16 tracks. Charge the distance from
// each track's own last observation, including its initial move from zero.
class TrackPoint {
    x = 0.0
    y = 0.0
    function travel(x, y) {
        local dx = x - this.x, dy = y - this.y
        if (dx < 0.0) dx = -dx
        if (dy < 0.0) dy = -dy
        this.x = x
        this.y = y
        return dx + dy
    }
}
function track_distance(points, n) {
    local total = 0.0
    for (local i = 0; i < n; ++i) {
        local k = (i + (i >> 3)) & 15
        local x = (((i * 73) & 255) - 128) * 0.125
        local y = (((i * 43) & 511) - 256) * 0.0625
        total += points[k].travel(x, y)
    }
    return total
}
function taxicab_tracks_kernel(n) {
    local points = []
    for (local k = 0; k < 16; ++k) points.append(TrackPoint())
    local total = track_distance(points, n)
    foreach (k, p in points) total += (k + 1) * (p.x - p.y)
    return total
}
