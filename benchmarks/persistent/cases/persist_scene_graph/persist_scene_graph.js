function persist_scene_graph_setup() {
  const root = new OoSceneNode(1.0, -0.5, 1.0, 1.0);
  for (let b = 0; b < 3; b++) {
    const branch = root.add_child(new OoSceneNode(0.5 + b * 0.25, -0.25 * b, 0.75, 0.875));
    for (let l = 0; l < 3; l++) {
      branch.add_child(new OoSceneNode(0.125 * (l + 1), 0.25 * (l - 1), 0.5, 0.5));
    }
  }
  return root;
}

function persist_scene_graph_step(root, i) {
  root.lx = ((i & 7) - 3) * 0.125;
  root.ly = (((i >> 3) & 7) - 3) * 0.125;
  return root.update_world(0.0, 0.0, 1.0, 1.0) * 0.001;
}
globalThis.persist_scene_graph_setup = persist_scene_graph_setup;
globalThis.persist_scene_graph_step = persist_scene_graph_step;
