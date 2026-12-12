function persist_scene_graph_setup() {
    local root = OoSceneNode(1.0, -0.5, 1.0, 1.0)
    for (local b = 0; b < 3; b++) {
        local branch = root.add_child(OoSceneNode(0.5 + b.tofloat() * 0.25, -0.25 * b.tofloat(), 0.75, 0.875))
        for (local l = 0; l < 3; l++) {
            branch.add_child(OoSceneNode(0.125 * (l + 1).tofloat(), 0.25 * (l - 1).tofloat(), 0.5, 0.5))
        }
    }
    return root
}

function persist_scene_graph_step(root, i) {
    root.lx = ((i & 7) - 3).tofloat() * 0.125
    root.ly = (((i >> 3) & 7) - 3).tofloat() * 0.125
    return root.update_world(0.0, 0.0, 1.0, 1.0) * 0.001
}
