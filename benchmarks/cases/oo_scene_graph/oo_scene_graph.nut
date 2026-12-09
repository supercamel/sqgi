class OoSceneNode {
    lx = 0.0
    ly = 0.0
    sx = 1.0
    sy = 1.0
    wx = 0.0
    wy = 0.0
    children = null
    constructor(lx, ly, sx, sy) {
        this.lx = lx
        this.ly = ly
        this.sx = sx
        this.sy = sy
        this.wx = 0.0
        this.wy = 0.0
        this.children = []
    }
    function add_child(c) {
        this.children.append(c)
        return c
    }
    function update_world(px, py, psx, psy) {
        this.wx = px + this.lx * psx
        this.wy = py + this.ly * psy
        local nsx = psx * this.sx
        local nsy = psy * this.sy
        local sum = this.wx * 0.5 + this.wy * 0.25
        local count = this.children.len()
        for (local i = 0; i < count; i++) {
            sum = sum + this.children[i].update_world(this.wx, this.wy, nsx, nsy)
        }
        return sum
    }
}

function oo_scene_graph_kernel(n) {
    local root = OoSceneNode(1.0, -0.5, 1.0, 1.0)
    for (local b = 0; b < 3; b++) {
        local branch = root.add_child(OoSceneNode(0.5 + b.tofloat() * 0.25, -0.25 * b.tofloat(), 0.75, 0.875))
        for (local l = 0; l < 3; l++) {
            branch.add_child(OoSceneNode(0.125 * (l + 1).tofloat(), 0.25 * (l - 1).tofloat(), 0.5, 0.5))
        }
    }
    local total = 0.0
    for (local i = 0; i < n; i++) {
        root.lx = ((i & 7) - 3).tofloat() * 0.125
        root.ly = (((i >> 3) & 7) - 3).tofloat() * 0.125
        total = total + root.update_world(0.0, 0.0, 1.0, 1.0) * 0.001
    }
    return total
}
