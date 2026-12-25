#pragma once

#include <initializer_list>

namespace minish {

// OAM stores X in nine bits, so in a widened view X and X - 512 can both be on
// screen. The entity that drew a piece tells which one is meant.
struct ObjectPiece { int raw_x = 0, raw_y = 0; unsigned tile = 0, palette = 0; };
struct EntityAnchor { int x = 0, y = 0; unsigned tile = 0, palette = 0; };
struct ObjectView { int left = 0, right = 0; bool vertical = false; };

class ObjectAnchorMatch {
public:
    ObjectAnchorMatch(ObjectPiece piece, ObjectView view)
        : piece_(piece), view_(view), x_(piece.raw_x), y_(piece.raw_y) {}

    void consider(const EntityAnchor& entity) {
        int y = piece_.raw_y;
        if (view_.vertical)
            for (int other : {piece_.raw_y - 256, piece_.raw_y + 256})
                if (distance(other, entity.y) < distance(y, entity.y)) y = other;
        const int dy = distance(y, entity.y);
        if (dy > kReach) return;
        // An entity's own tiles start at its VRAM slot and share its palette.
        // Shadows and effects do not, so for them the nearest anchor decides.
        const bool own = ((piece_.tile - entity.tile) & 0x3FFu) < 0x40u &&
            piece_.palette == entity.palette;
        for (int x : {piece_.raw_x, piece_.raw_x - 512}) {
            // The game only submits pieces that touch the view. Reading one as
            // off-screen would hide a sprite the player must see.
            if (x <= -view_.left - kMaxSize || x >= 240 + view_.right) continue;
            const int dx = distance(x, entity.x);
            if (dx > kReach) continue;
            const int score = dx + dy + (own ? 0 : kNotOwner);
            if (score >= score_) continue;
            score_ = score; x_ = x; y_ = y;
        }
    }

    bool matched() const { return score_ != kNone; }
    int x() const { return x_; }
    int y() const { return y_; }

private:
    static constexpr int kReach = 64, kMaxSize = 64;
    static constexpr int kNotOwner = 1024, kNone = 0x7FFFFFFF;
    static int distance(int a, int b) { return a < b ? b - a : a - b; }
    ObjectPiece piece_;
    ObjectView view_;
    int score_ = kNone, x_, y_;
};

}  // namespace minish
