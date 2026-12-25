#pragma once

namespace minish {

// The part of the expanded picture a zoomed view shows, in native-relative
// coordinates.
struct HudView {
    int percent = 100, x = 0, y = 0, width = 0, height = 0;
    int world(int pixels) const { return (pixels * 100 + percent / 2) / percent; }
    int screen(int pixels) const { return pixels * percent / 100; }
};

// Hearts and the charge bar, dungeon keys and rupees on the native HUD layer.
inline bool hud_sample(int x, int y, unsigned flags) {
    return (!(flags & 0x10u) && x >= 0 && x < 96 && y >= 8 && y < 32) ||
        (!(flags & 0x80u) && x >= 200 && x < 232 && y >= 128 && y < 144) ||
        (!(flags & 0x40u) && x >= 192 && x < 232 && y >= 144 && y < 160);
}

// The HUD of a zoomed view: its corners show the native HUD in screen size (1),
// the HUD's native place is empty (-1), all else is unchanged (0).
inline int zoomed_hud(const HudView& view, unsigned flags, int x, int y, int* sx, int* sy) {
    const int u = x - view.x, v = y - view.y;
    if (u >= 0 && v >= 0 && u < view.width && v < view.height) {
        int tx = view.screen(u), ty = view.screen(v);
        if (tx < 96 && ty < 32 && hud_sample(tx, ty, flags)) {
            *sx = tx; *sy = ty; return 1;
        }
        tx = 239 - view.screen(view.width - 1 - u);
        ty = 159 - view.screen(view.height - 1 - v);
        if (tx >= 192 && ty >= 128 && hud_sample(tx, ty, flags)) {
            *sx = tx; *sy = ty; return 1;
        }
    }
    return hud_sample(x, y, flags) ? -1 : 0;
}

// Everything the HUD can touch lies where one of these column bands crosses one
// of these row bands: the native place and the moved copy, left/top then
// right/bottom.
struct HudBands {
    struct Band { int begin, end; };
    static constexpr int kFar = 1 << 20;
    Band columns[4], rows[4];

    static HudBands zoomed(const HudView& view) {
        const auto reach = [&](int pixels) {
            return (pixels * 100 + view.percent - 1) / view.percent;
        };
        const int right = view.x + view.width, bottom = view.y + view.height;
        return {{{0, 96}, {192, 240}, {view.x, view.x + reach(96)}, {right - reach(48), right}},
                {{8, 32}, {128, 160}, {view.y, view.y + reach(32)}, {bottom - reach(32), bottom}}};
    }
    static HudBands margins(int left, int right, int top, int bottom) {
        return {{{0, 96}, {192, 240}, {-left, 96 - left}, {192 + right, 240 + right}},
                {{8, 32}, {128, 160}, {8 - top, 32 - top}, {128 + bottom, 160 + bottom}}};
    }

    // Samples from here on that no band holds; 0 inside a band.
    static int clear(const Band (&bands)[4], int at) {
        int run = kFar;
        for (const Band& band : bands) {
            if (at >= band.begin && at < band.end) return 0;
            if (at < band.begin && band.begin - at < run) run = band.begin - at;
        }
        return run;
    }
    // The area right of and below (x,y) that the HUD leaves alone.
    bool span(int x, int y, int* width, int* height) const {
        *width = *height = kFar;
        if (const int run = clear(rows, y)) { *height = run; return true; }
        if (const int run = clear(columns, x)) { *width = run; return true; }
        return false;
    }
};

}  // namespace minish
