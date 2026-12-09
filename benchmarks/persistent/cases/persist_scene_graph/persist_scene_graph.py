class PersistSceneNode:
    __slots__ = ("lx", "ly", "sx", "sy", "wx", "wy", "children")
    def __init__(self, lx, ly, sx, sy):
        self.lx = lx
        self.ly = ly
        self.sx = sx
        self.sy = sy
        self.wx = 0.0
        self.wy = 0.0
        self.children = []
    def add_child(self, c):
        self.children.append(c)
        return c
    def update_world(self, px, py, psx, psy):
        self.wx = px + self.lx * psx
        self.wy = py + self.ly * psy
        nsx = psx * self.sx
        nsy = psy * self.sy
        s = self.wx * 0.5 + self.wy * 0.25
        for c in self.children:
            s = s + c.update_world(self.wx, self.wy, nsx, nsy)
        return s

def persist_scene_graph_setup():
    root = PersistSceneNode(1.0, -0.5, 1.0, 1.0)
    for b in range(3):
        branch = root.add_child(PersistSceneNode(0.5 + float(b) * 0.25, -0.25 * float(b), 0.75, 0.875))
        for l in range(3):
            branch.add_child(PersistSceneNode(0.125 * float(l + 1), 0.25 * float(l - 1), 0.5, 0.5))
    return root

def persist_scene_graph_step(root, i):
    root.lx = float((i & 7) - 3) * 0.125
    root.ly = float(((i >> 3) & 7) - 3) * 0.125
    return root.update_world(0.0, 0.0, 1.0, 1.0) * 0.001
