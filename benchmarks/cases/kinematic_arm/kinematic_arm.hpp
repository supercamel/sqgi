#pragma once

BENCH_NOINLINE double kinematic_arm(Int n) {
    struct Pose {
        double x, y, c, s;
        Pose extend(double angle, double length) const {
            double u = std::cos(angle), v = std::sin(angle);
            double nextC = c * u - s * v, nextS = s * u + c * v;
            return {x + length * nextC, y + length * nextS, nextC, nextS};
        }
        double error2(double targetX, double targetY) const {
            double dx = x - targetX, dy = y - targetY;
            return dx * dx + dy * dy;
        }
    };
    struct Joint {
        double length, rate, angle;
        Pose turn(Pose parent, double goal) {
            angle += (goal - angle) * rate;
            return parent.extend(angle, length);
        }
    };
    struct Arm {
        Pose origin{0, 0, 1, 0};
        Joint shoulder{2, 0.125, 0}, elbow{1.5, 0.25, 0}, tool{0.25, 0.5, 0};
        Joint *wrist = nullptr;
        double stepPose(double x, double y) {
            Pose a = shoulder.turn(origin, x);
            Pose b = elbow.turn(a, y - shoulder.angle);
            Pose c = wrist->turn(b, x * y);
            Pose tip = tool.turn(c, -wrist->angle);
            return tip.error2(3 + x, y) + b.error2(2, y) * 0.25;
        }
    } arm;
    Joint normal{1, 0.25, 0}, spare{0.75, 0.5, 0};
    double total = 0;
    for (Int i = 0; i < n; ++i) {
        if ((i & 127) == 0) arm.wrist = (i & 128) ? &spare : &normal;
        total += arm.stepPose(((i * 7 & 255) - 128) / 128.0, ((i * 11 & 127) - 64) / 64.0);
    }
    return total;
}
