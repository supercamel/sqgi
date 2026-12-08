#pragma once
#include <memory>
#include <vector>

namespace oo_scene_ns {
struct SceneNode {
    double lx, ly, sx, sy, wx, wy;
    std::vector<std::unique_ptr<SceneNode>> children;
    SceneNode(double lx_, double ly_, double sx_, double sy_)
        : lx(lx_), ly(ly_), sx(sx_), sy(sy_), wx(0.0), wy(0.0) {}
    SceneNode *add_child(std::unique_ptr<SceneNode> c) {
        SceneNode *p = c.get();
        children.push_back(std::move(c));
        return p;
    }
    double update_world(double px, double py, double psx, double psy) {
        wx = px + lx * psx;
        wy = py + ly * psy;
        double nsx = psx * sx;
        double nsy = psy * sy;
        double sum = wx * 0.5 + wy * 0.25;
        for (size_t i = 0; i < children.size(); ++i) {
            sum = sum + children[i]->update_world(wx, wy, nsx, nsy);
        }
        return sum;
    }
};
} // namespace oo_scene_ns

BENCH_NOINLINE double oo_scene_graph(Int n) {
    using namespace oo_scene_ns;
    SceneNode root(1.0, -0.5, 1.0, 1.0);
    for (Int b = 0; b < 3; ++b) {
        SceneNode *branch = root.add_child(std::unique_ptr<SceneNode>(
            new SceneNode(0.5 + static_cast<double>(b) * 0.25, -0.25 * static_cast<double>(b), 0.75, 0.875)));
        for (Int l = 0; l < 3; ++l) {
            branch->add_child(std::unique_ptr<SceneNode>(
                new SceneNode(0.125 * static_cast<double>(l + 1), 0.25 * static_cast<double>(l - 1), 0.5, 0.5)));
        }
    }
    double total = 0.0;
    for (Int i = 0; i < n; ++i) {
        root.lx = static_cast<double>((i & 7) - 3) * 0.125;
        root.ly = static_cast<double>(((i >> 3) & 7) - 3) * 0.125;
        total = total + root.update_world(0.0, 0.0, 1.0, 1.0) * 0.001;
    }
    return total;
}
