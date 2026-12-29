#pragma once

namespace MCC::Online::RespawnChoice {
    struct Mate {
        float x, y, z;
        bool grounded;
        bool safe;
    };

    constexpr float kGroupRadius = 30.0f;

    inline int Pick(const Mate* mates, int count, bool waited_long) {
        if (mates == nullptr || count <= 0) return -1;

        constexpr float kRadius2 = kGroupRadius * kGroupRadius;
        auto within = [&](int a, int b) {
            float dx = mates[a].x - mates[b].x;
            float dy = mates[a].y - mates[b].y;
            float dz = mates[a].z - mates[b].z;
            return dx * dx + dy * dy + dz * dz <= kRadius2;
        };

        auto near_count = [&](int i) {
            int n = 0;
            for (int j = 0; j < count; ++j)
                if (within(i, j)) ++n;
            return n;
        };

        int anchor = 0;
        int best_near = -1;
        for (int i = 0; i < count; ++i) {
            int n = near_count(i);
            if (n > best_near) {
                best_near = n;
                anchor = i;
            }
        }

        auto best_where = [&](bool in_group, bool need_safe) {
            int best = -1;
            int best_score = -1;
            for (int i = 0; i < count; ++i) {
                if (!mates[i].grounded) continue;
                if (need_safe && !mates[i].safe) continue;
                if (in_group && !within(anchor, i)) continue;
                int n = near_count(i);
                if (n > best_score) {
                    best_score = n;
                    best = i;
                }
            }
            return best;
        };

        int pick = best_where(true, true);
        if (pick != -1 || !waited_long) return pick;
        pick = best_where(true, false);
        if (pick != -1) return pick;
        return best_where(false, false);
    }
}
