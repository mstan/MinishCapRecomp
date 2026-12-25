#include "minish_hud_layout.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
using minish::HudBands;
using minish::HudView;

// The widest picture a view level draws, and a little more.
constexpr int kLeft = -560, kRight = 800, kTop = -340, kBottom = 500;

[[noreturn]] void fail(const char* what, int percent, int x, int y) {
    std::fprintf(stderr, "%s at %d%%, %d,%d\n", what, percent, x, y);
    std::exit(1);
}

// A clear row or column must be clear everywhere, and for as long as promised.
template <class Hud>
void check(const HudBands& bands, int percent, const Hud& hud) {
    int moved = 0, clear = 0;
    for (int y = kTop; y < kBottom; ++y) {
        const int run = HudBands::clear(bands.rows, y);
        for (int i = 1; i < run && y + i < kBottom; ++i)
            if (!HudBands::clear(bands.rows, y + i)) fail("row run too long", percent, 0, y);
        for (int x = kLeft; x < kRight; ++x) {
            const int action = hud(x, y);
            moved += action != 0;
            int width = 0, height = 0;
            if (!bands.span(x, y, &width, &height)) continue;
            ++clear;
            if (action) fail("HUD inside a clear area", percent, x, y);
            if (width < 1 || height < 1) fail("empty area", percent, x, y);
        }
    }
    for (int x = kLeft; x < kRight; ++x) {
        const int run = HudBands::clear(bands.columns, x);
        for (int i = 1; i < run && x + i < kRight; ++i)
            if (!HudBands::clear(bands.columns, x + i)) fail("column run too long", percent, x, 0);
    }
    if (!moved) fail("HUD missing", percent, 0, 0);
    // The point of the bands: nearly all of the picture needs no single asking.
    if (clear < (kRight - kLeft) * (kBottom - kTop) * 3 / 4) fail("bands too wide", percent, 0, 0);
}
}

int main() {
    for (int percent : {50, 67, 80, 100, 125, 150, 200})
        for (int wide : {240, 284, 380}) {
            const int width = (wide * 100 + percent / 2) / percent;
            const int height = (160 * 100 + percent / 2) / percent;
            for (int step : {0, 1, 37, 100}) {
                const HudView view{percent, (240 - width) * step / 100, (160 - height) * step / 100,
                                   width, height};
                for (unsigned flags : {0u, 0x10u, 0x40u, 0x80u})
                    check(HudBands::zoomed(view), percent, [&](int x, int y) {
                        int sx = 0, sy = 0;
                        return minish::zoomed_hud(view, flags, x, y, &sx, &sy);
                    });
            }
        }
    // Pinned to the corners of a view with plain margins.
    for (int side : {0, 22, 120})
        for (int edge : {0, 12, 90})
            check(HudBands::margins(side, side, edge, edge), 100, [&](int x, int y) {
                const auto top = [&](int row) { return row < 32 && minish::hud_sample(x + side, row, 0); };
                const auto bottom = [&](int row) { return row >= 128 && minish::hud_sample(x - side, row, 0); };
                return minish::hud_sample(x, y, 0) || top(y) || top(y + edge) || bottom(y) || bottom(y - edge);
            });
    std::puts("HUD layout ok");
}
